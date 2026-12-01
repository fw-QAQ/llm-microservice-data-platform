#include <chrono>
#include <cstdint>
#include <iostream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <utility>

#include <etcd/Watcher.hpp>

#include "etcd.h"
#include "log.h"
#include "util.h"

namespace bitesvc
{

namespace
{

// 用标准库生成实验用实例标识
std::string generate_instance_id()
{
    std::random_device rd;

    std::mt19937_64 engine(rd());

    std::stringstream ss;

    ss << std::hex
       << engine()
       << engine();

    return ss.str();
}

// 等待 Etcd 连接成功
void wait_for_connection(etcd::Client &client)
{
    while (!client.head().get().is_ok())
    {
        std::cerr
            << "[Etcd] 连接服务器失败，准备重试"
            << std::endl;

        std::this_thread::sleep_for(
            std::chrono::seconds(1)
        );
    }
}

} // anonymous namespace


// SvcProvider 构造函数
SvcProvider::SvcProvider(
    const std::string& reg_center_addr,
    const std::string& svc_name,
    const std::string& svc_addr)
    : _reg_center_addr(reg_center_addr),
      _instance_id(biteutil::Random::code()),
      _svc_name(svc_name),
      _svc_addr(svc_addr)
{
}


SvcWatcher::SvcWatcher(const std::string& reg_center_addr,
    ModCallbck&& online_callback, ModCallbck&& offline_callback)
    : _reg_center_addr(reg_center_addr),
      _online_callback(std::move(online_callback)),
      _offline_callback(std::move(offline_callback)) {
}
std::string SvcProvider::make_key()
{

    std::stringstream ss;
    ss << "/" << _svc_name << "/" << _instance_id;
    return ss.str();
}
bool SvcProvider::registry()
{

    etcd::Client client(_reg_center_addr);

    wait_for_connection(client);
    auto lease_resp = client.leasegrant(3).get();
    if (!lease_resp.is_ok())
    {
        std::cerr
            << "[Etcd] 申请租约失败: "
            << lease_resp.error_code()
            << " - "
            << lease_resp.error_message()
            << std::endl;

        return false;
    }
    auto lease_id = lease_resp.value().lease();

    std::cout << "[Put] 租约 ID: "
              << lease_id << std::endl;
    auto resp = client.put(make_key(), _svc_addr, lease_id).get();
    if (!resp.is_ok())
    {
        std::cerr
            << "[Etcd] 写入数据失败: "
            << resp.error_code()
            << " - "
            << resp.error_message()
            << std::endl;

        return false;
    }
    std::cout << "[Put] 注册成功: "
              << make_key() << " = " << _svc_addr
              << std::endl;


    auto handler = [](std::exception_ptr eptr)
    {
        if (!eptr)
        {
            return;
        }

        try
        {
            std::rethrow_exception(eptr);
        }
        catch (const std::exception& e)
        {
            std::cerr << "[KeepAlive] 续租异常: "
                      << e.what()
                      << std::endl;
        }
    };

    _keepalive = std::make_shared<etcd::KeepAlive>(_reg_center_addr,handler,3,lease_id);
    std::cout << "[Put] KeepAlive 已启动"
              << std::endl;


    return true;
}
SvcWatcher::~SvcWatcher() noexcept {
    stop();
}

bool SvcWatcher::isStopRequested() const {
    std::lock_guard<std::mutex> lock(_stateMutex);
    return _stopRequested;
}

void SvcWatcher::finishStarting() {
    std::lock_guard<std::mutex> lock(_stateMutex);
    _starting = false;
    _startingThread = std::thread::id{};
    // 在状态锁内通知；stop 获得锁时，这里已经完成对状态的最后一次访问。
    _stateChanged.notify_all();
}

bool SvcWatcher::waitForConnection(etcd::SyncClient& client) {
    static constexpr auto RETRY_INTERVAL = std::chrono::seconds(1);
    while (!isStopRequested()) {
        if (client.head().is_ok()) {
            return !isStopRequested();
        }
        if (bitelog::g_logger) {
            WRN("Etcd 连接失败，等待重试: {}", _reg_center_addr);
        }
        // condition_variable::wait_for 会暂时释放状态锁；stop 可以立即设置标志并唤醒等待。
        // 使用谓词处理虚假唤醒，避免收到停止请求后仍固定 sleep 一整秒。
        std::unique_lock<std::mutex> lock(_stateMutex);
        if (_stateChanged.wait_for(lock, RETRY_INTERVAL, [this] { return _stopRequested; })) {
            return false;
        }
    }
    return false;
}

std::string SvcWatcher::parse_key(const std::string& key) {
    std::vector<std::string> parts;
    biteutil::STR::split(key, "/", parts);
    if (parts.size() != 2 || key != "/" + parts[0] + "/" + parts[1]) {
        return "";
    }
    return parts[0];
}

void SvcWatcher::callback(const etcd::Response& resp) {
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        if (_stopRequested) {
            return;
        }
        _callbackThread = std::this_thread::get_id();
    }
    try {
        if (!resp.is_ok()) {
            if (bitelog::g_logger) {
                ERR("Etcd 监控事件失败: {}，原因: {}", resp.error_code(), resp.error_message());
            }
        } else {
            for (const auto& event : resp.events()) {
                if (isStopRequested()) {
                    break;
                }
                const auto serviceName = parse_key(event.kv().key());
                if (serviceName.empty()) {
                    continue;
                }
                if (event.event_type() == etcd::Event::EventType::PUT) {
                    const auto address = event.kv().as_string();
                    if (_online_callback && !address.empty()) {
                        _online_callback(serviceName, address);
                    }
                } else if (event.event_type() == etcd::Event::EventType::DELETE_) {
                    const auto address = event.prev_kv().as_string();
                    if (_offline_callback && !address.empty()) {
                        _offline_callback(serviceName, address);
                    }
                }
            }
        }
    } catch (const std::exception& error) {
        if (bitelog::g_logger) {
            ERR("Etcd 服务事件回调异常: {}", error.what());
        }
    } catch (...) {
        if (bitelog::g_logger) {
            ERR("{}", "Etcd 服务事件回调发生未知异常");
        }
    }
    std::lock_guard<std::mutex> lock(_stateMutex);
    _callbackThread = std::thread::id{};
}

bool SvcWatcher::watch() {
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        if (_stopRequested || _starting) {
            return false;
        }
        if (_watcher) {
            return true;
        }
        _starting = true;
        _startingThread = std::this_thread::get_id();
    }
    try {
        auto client = std::make_shared<etcd::SyncClient>(_reg_center_addr);
        // 初始化本来就在调用方的工作线程中执行，使用同步客户端直接取得结果，避免再创建异步任务。
        // 仅停止标志无法打断在途 RPC；给探测和快照调用设置截止时间，限制停止时的等待。
        // 该超时用于普通 RPC；持续事件监控由 Watcher::Cancel 主动终止。
        client->set_grpc_timeout(std::chrono::seconds(1));
        if (!waitForConnection(*client)) {
            finishStarting();
            return false;
        }
        const auto response = client->ls("/");
        if (!response.is_ok()) {
            if (bitelog::g_logger) {
                ERR("读取 Etcd 服务快照失败: {}，原因: {}", response.error_code(), response.error_message());
            }
            finishStarting();
            return false;
        }
        for (std::size_t index = 0; index < response.keys().size() && !isStopRequested(); ++index) {
            const auto serviceName = parse_key(response.key(index));
            const auto address = response.value(index).as_string();
            if (_online_callback && !serviceName.empty() && !address.empty()) {
                _online_callback(serviceName, address);
            }
        }
        if (isStopRequested()) {
            finishStarting();
            return false;
        }
        // 从快照的下一 revision 接收事件，覆盖读取快照和建立监控之间发生的节点变化。
        auto watcher = std::make_shared<etcd::Watcher>(*client, "/", response.index() + 1,
            [this](const etcd::Response& event) { callback(event); }, true);
        bool published = false;
        {
            std::lock_guard<std::mutex> lock(_stateMutex);
            if (!_stopRequested) {
                _client = client;
                _watcher = watcher;
                published = true;
            }
        }
        if (!published) {
            // stop 可能发生在 Watcher 构造期间；不发布该实例，直接取消，避免漏掉停止请求。
            watcher->Cancel();
        }
        finishStarting();
        return published;
    } catch (...) {
        // 不论哪个初始化步骤抛出异常，都要解除 stop 对初始化状态的等待。
        finishStarting();
        throw;
    }
}

void SvcWatcher::stop() {
    {
        std::lock_guard<std::mutex> lock(_stateMutex);
        const auto current = std::this_thread::get_id();
        if (current == _startingThread || current == _callbackThread) {
            throw std::logic_error("SvcWatcher::stop 必须从初始化和事件回调以外的控制线程调用");
        }
    }
    std::lock_guard<std::mutex> stopping(_stopMutex);
    std::shared_ptr<etcd::SyncClient> client;
    std::shared_ptr<etcd::Watcher> watcher;
    {
        std::unique_lock<std::mutex> lock(_stateMutex);
        if (_stopRequested && !_starting && !_watcher) {
            return;
        }
        _stopRequested = true;
        _stateChanged.notify_all();
        _stateChanged.wait(lock, [this] { return !_starting; });
        client = std::move(_client);
        watcher = std::move(_watcher);
    }
    // Cancel 内部会等待事件线程结束；必须释放状态锁后再调用，让在途 callback 能正常退出。
    // stopMutex 则一直持有，保证并发 stop 不会对同一个 Watcher 同时执行 Cancel/Wait。
    if (watcher) {
        watcher->Cancel();
        // 先销毁监控的流、上下文及 Stub，再释放客户端，保持底层通道的依赖顺序。
        watcher.reset();
    }
    client.reset();
    if (bitelog::g_logger) {
        INF("服务发现已停止: {}", _reg_center_addr);
    }
}

} // namespace bitesvc
