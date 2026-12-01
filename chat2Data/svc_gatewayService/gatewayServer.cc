#include <algorithm>
#include <exception>
#include <future>
#include <stdexcept>
#include <unordered_set>
#include <utility>

#include <sys/socket.h>

#include <bite_scaffold/etcd.h>
#include <bite_scaffold/log.h>
#include <bite_scaffold/rpc.h>
#include <httplib.h>

#include "gatewayServer.h"
#include "gatewayServiceImpl.h"

namespace GatewayService {
namespace {

static constexpr int MAX_PORT = 65535;
static constexpr int HTTP_TIMEOUT_SECONDS = 300;  // 文档要求读写超时为 5 分钟。

/** @brief 检查日志前置条件，避免日志宏解引用未初始化的全局日志对象。 */
void requireLogger() {
    if (!bitelog::g_logger) {
        throw std::logic_error("构建网关前需要初始化 bitelog");
    }
}

/**
 * @brief 校验监听地址和端口；0 端口允许系统选择临时端口。
 * @param address 非空监听地址。
 * @param port 0~65535 范围内的端口。
 * @throws std::invalid_argument 地址为空或端口越界。
 */
void validateHttpAddress(const std::string& address, int port) {
    if (address.empty() || port < 0 || port > MAX_PORT) {
        ERR("HTTP 监听配置不合法: {}:{}", address, port);
        throw std::invalid_argument("监听地址不能为空，端口必须在 0~65535 范围内");
    }
}

/**
 * @brief 为一轮服务发现登记服务并创建监控，首轮构建和重启使用相同的节点维护逻辑。
 * @param etcdAddress Etcd 地址。
 * @param serviceNames 允许维护的服务名称。
 * @param serviceChannels 本轮新建的信道管理器，不继承停服期间可能失效的节点。
 * @return 尚未启动的监控对象，回调按值持有本轮信道管理器。
 */
std::shared_ptr<bitesvc::SvcWatcher> createServiceWatcher(const std::string& etcdAddress,
    const std::vector<std::string>& serviceNames, const std::shared_ptr<biterpc::SvcChannels>& serviceChannels) {
    for (const auto& name : serviceNames) {
        serviceChannels->setWatch(name);
        INF("登记需要监控的服务: {}", name);
    }
    // 两个回调共享信道管理器；监控线程不捕获 Builder 或 GatewayServer 的 this 指针。
    // 只维护配置内的服务，Etcd 中其他应用的节点不会进入网关的信道集合。
    auto online = [channels = serviceChannels, names = serviceNames](std::string name, std::string address) {
        if (std::find(names.begin(), names.end(), name) == names.end()) {
            return;
        }
        try {
            channels->addNode(name, address);
            INF("后端服务上线: {}，地址: {}", name, address);
        } catch (const std::exception& error) {
            ERR("维护后端上线节点失败: {}，原因: {}", name, error.what());
        }
    };
    auto offline = [channels = serviceChannels, names = serviceNames](std::string name, std::string address) {
        if (std::find(names.begin(), names.end(), name) == names.end()) {
            return;
        }
        try {
            channels->delNode(name, address);
            INF("后端服务下线: {}，地址: {}", name, address);
        } catch (const std::exception& error) {
            ERR("维护后端下线节点失败: {}，原因: {}", name, error.what());
        }
    };
    return std::make_shared<bitesvc::SvcWatcher>(etcdAddress, std::move(online), std::move(offline));
}

}  // namespace

GatewayServer::GatewayServer(const std::string& address, int port)
    : _address(address), _port(port), _listeningPort(0), _routesBound(false) {
    requireLogger();
    validateHttpAddress(_address, _port);
    INF("网关服务器初始化完成: {}:{}", _address, _port);
}

GatewayServer::~GatewayServer() noexcept {
    try {
        stop();
        INF("{}", "网关服务器已销毁");
    } catch (...) {
        // 析构函数不能传播异常；正常路径由 stop 完成监听线程的回收。
        // 生命周期同步失败时继续销毁 joinable 线程不安全，按标准库约定终止进程。
        std::terminate();
    }
}

bool GatewayServer::start() {
    std::lock_guard<std::mutex> lock(_lifecycleMutex);
    if (!_httpServer || !_serviceImpl || !_routesBound) {
        ERR("{}", "网关启动失败: 必须先注入组件并绑定路由");
        throw std::logic_error("启动网关前需要注入组件并绑定路由");
    }
    if (_httpServer->is_running()) {
        INF("网关服务器已经运行，忽略重复启动: {}:{}", _address, _listeningPort);
        return true;
    }
    if (_httpThread.joinable()) {
        _httpThread.join();
        // 上一轮 HTTP 可能意外结束，重启前也要清理仍在运行的服务发现。
        stopServiceDiscovery();
    }
    try {
        startServiceDiscovery();
        // stop 在未运行时也会清除 httplib 的 decommission 标记，允许同一实例重新启动。
        _httpServer->stop();

        // promise/future 只传递本轮端口绑定结果：监听线程负责绑定，避免创建线程失败后遗留监听套接字。
        // future.get 会等待绑定完成，并把线程启动阶段的异常重新抛到当前控制线程。
        std::promise<int> bindingResult;
        auto boundPort = bindingResult.get_future();
        // server 是借用指针，所有权留在本对象；stop 和析构会先 join，再销毁 HTTP 和接口实例。
        _httpThread = std::thread([server = _httpServer.get(), address = _address, port = _port,
                                  result = std::move(bindingResult)]() mutable {
            bool bindingReported = false;
            try {
                const int actualPort = port == 0 ? server->bind_to_any_port(address)
                                                : (server->bind_to_port(address, port) ? port : -1);
                result.set_value(actualPort);
                bindingReported = true;
                if (actualPort <= 0) {
                    ERR("网关端口绑定失败: {}:{}", address, port);
                } else if (!server->listen_after_bind()) {
                    ERR("网关 HTTP 监听失败: {}:{}", address, actualPort);
                }
            } catch (...) {
                if (!bindingReported) {
                    result.set_exception(std::current_exception());
                }
                ERR("网关监听线程异常退出: {}:{}", address, port);
            }
            // 线程无论正常结束还是启动失败都唤醒 wait_until_ready，避免控制线程永久等待。
            server->decommission();
            INF("网关监听线程结束: {}:{}", address, port);
        });

        const int actualPort = boundPort.get();
        _httpServer->wait_until_ready();
        if (actualPort <= 0 || !_httpServer->is_running()) {
            throw std::runtime_error("网关 HTTP 启动失败: " + _address + ":" + std::to_string(_port));
        }
        _listeningPort = actualPort;
        INF("网关 HTTP 服务器启动完成: {}:{}", _address, _listeningPort);
        return true;
    } catch (...) {
        _httpServer->stop();
        if (_httpThread.joinable()) {
            _httpThread.join();
        }
        stopServiceDiscovery();
        ERR("网关服务器启动失败，已回收 HTTP 和服务发现: {}:{}", _address, _port);
        return false;
    }
}

void GatewayServer::stop() {
    std::lock_guard<std::mutex> lock(_lifecycleMutex);
    if (_httpThread.joinable()) {
        if (_httpServer->is_running()) {
            INF("正在停止网关 HTTP 服务器: {}:{}", _address, _listeningPort);
            _httpServer->stop();
        }
        // 等待本轮所有 HTTP 请求退出后，才能停止请求可能使用的信道维护和事件回调。
        _httpThread.join();
        INF("网关 HTTP 服务器停止完成: {}:{}", _address, _listeningPort);
    }
    // 即使 HTTP 未启动或已经意外结束，也必须处理尚在连接重试的服务发现。
    stopServiceDiscovery();
    INF("{}", "网关服务器已完整停止");
}

bool GatewayServer::isRunning() const {
    std::lock_guard<std::mutex> lock(_lifecycleMutex);
    const bool running = _httpServer && _httpServer->is_running();
    DBG("网关 HTTP 运行状态: {}", running);
    return running;
}

int GatewayServer::getPort() const {
    std::lock_guard<std::mutex> lock(_lifecycleMutex);
    DBG("网关 HTTP 实际端口: {}", _listeningPort);
    return _listeningPort;
}

void GatewayServer::setServer(std::unique_ptr<httplib::Server> server) {
    std::lock_guard<std::mutex> lock(_lifecycleMutex);
    if (!server) {
        ERR("{}", "注入 HTTP 服务器失败: 实例为空");
        throw std::invalid_argument("HTTP 服务器不能为空");
    }
    if (_routesBound || server->is_running()) {
        ERR("{}", "注入 HTTP 服务器失败: 路由已经绑定或传入实例正在运行");
        throw std::logic_error("HTTP 实例必须在路由绑定前注入且尚未运行");
    }
    _httpServer = std::move(server);
    INF("{}", "HTTP 服务器实例注入完成");
}

void GatewayServer::setServiceImpl(std::unique_ptr<GatewayServiceImpl> serviceImpl) {
    std::lock_guard<std::mutex> lock(_lifecycleMutex);
    if (!serviceImpl) {
        ERR("{}", "注入网关接口失败: 实例为空");
        throw std::invalid_argument("网关接口实例不能为空");
    }
    if (_routesBound) {
        ERR("{}", "注入网关接口失败: 路由已经绑定");
        throw std::logic_error("接口实例必须在路由绑定前注入");
    }
    _serviceImpl = std::move(serviceImpl);
    INF("{}", "网关接口实例注入完成");
}

void GatewayServer::bindRoutes() {
    std::lock_guard<std::mutex> lock(_lifecycleMutex);
    if (!_httpServer || !_serviceImpl || _httpServer->is_running()) {
        ERR("{}", "绑定路由失败: 组件未配置或 HTTP 服务器正在运行");
        throw std::logic_error("必须在组件注入完成且尚未监听时绑定路由");
    }
    if (_routesBound) {
        INF("{}", "网关路由已经绑定，忽略重复绑定");
        return;
    }
    try {
        _serviceImpl->bindRoutes(*_httpServer);
        _routesBound = true;
        INF("{}", "网关服务器路由绑定完成");
    } catch (...) {
        // httplib 没有清空全部路由的接口；释放本轮 HTTP 实例，避免重试时保留部分注册的回调。
        _httpServer.reset();
        ERR("{}", "网关路由绑定失败，已移除不完整的 HTTP 实例");
        throw;
    }
}

void GatewayServer::setServiceDiscovery(std::string etcdAddress, std::vector<std::string> serviceNames,
    std::shared_ptr<bitesvc::SvcWatcher> serviceWatcher) {
    std::lock_guard<std::mutex> lock(_lifecycleMutex);
    if (etcdAddress.empty() || serviceNames.empty() || !serviceWatcher) {
        throw std::invalid_argument("服务发现配置和监控对象不能为空");
    }
    if (_serviceWatcher || _discoveryThread.joinable() || _routesBound) {
        throw std::logic_error("服务发现必须在首次绑定路由前配置一次");
    }
    _etcdAddress = std::move(etcdAddress);
    _serviceNames = std::move(serviceNames);
    _serviceWatcher = std::move(serviceWatcher);
    INF("{}", "服务发现配置已保存");
}

void GatewayServer::startServiceDiscovery() {
    // 私有启停辅助函数由持锁的 start/stop 调用，避免重复获取同一把非递归 mutex。
    if (_etcdAddress.empty() || _serviceNames.empty()) {
        throw std::logic_error("启动网关前需要配置服务发现");
    }
    if (!_serviceWatcher) {
        auto channels = std::make_shared<biterpc::SvcChannels>();
        auto watcher = createServiceWatcher(_etcdAddress, _serviceNames, channels);
        // HTTP 尚未启动，所有旧请求已经结束；保持接口对象地址不变，路由中的 this 仍然有效。
        _serviceImpl->setServiceDiscovery(std::move(channels), watcher);
        _serviceWatcher = std::move(watcher);
        INF("{}", "服务发现和信道管理器已重建");
    }
    _discoveryThread = std::thread([watcher = _serviceWatcher] {
        try {
            if (!watcher->watch()) {
                WRN("{}", "服务发现初始化未完成或已收到停止请求");
            } else {
                INF("{}", "网关服务发现已启动");
            }
        } catch (const std::exception& error) {
            ERR("网关服务发现发生异常: {}", error.what());
        } catch (...) {
            ERR("{}", "网关服务发现发生未知异常");
        }
    });
    INF("{}", "服务发现初始化线程已启动");
}

void GatewayServer::stopServiceDiscovery() {
    if (!_serviceWatcher && !_discoveryThread.joinable()) {
        return;
    }
    if (_serviceWatcher) {
        // stop 会唤醒连接重试并取消事件监控；必须先请求停止，再等待初始化线程退出。
        _serviceWatcher->stop();
    }
    if (_discoveryThread.joinable()) {
        _discoveryThread.join();
    }
    _serviceWatcher.reset();
    INF("{}", "服务发现监控和初始化线程已回收");
}

GatewayServerBuilder::GatewayServerBuilder()
    : _address("0.0.0.0"), _port(9000), _etcdAddress("http://dev-etcd:2379"),
      _serviceNames{"userService", "FileService", "DataBaseService", "AIService"} {
    requireLogger();
    INF("{}", "网关服务器构建器初始化完成");
}

GatewayServerBuilder& GatewayServerBuilder::setHttpServer(std::string address, int port) {
    if (_server) {
        ERR("{}", "HTTP 配置修改失败: 服务器已经构建");
        throw std::logic_error("成功构建后不能修改当前构建器的配置");
    }
    validateHttpAddress(address, port);
    _address = std::move(address);
    _port = port;
    INF("配置网关 HTTP 监听: {}:{}", _address, _port);
    return *this;
}

GatewayServerBuilder& GatewayServerBuilder::setServiceDiscovery(
    std::string etcdAddress, std::vector<std::string> serviceNames) {
    if (_server) {
        ERR("{}", "服务发现配置修改失败: 服务器已经构建");
        throw std::logic_error("成功构建后不能修改当前构建器的配置");
    }
    if (etcdAddress.empty() || serviceNames.empty()) {
        ERR("{}", "服务发现配置不合法: Etcd 地址或服务列表为空");
        throw std::invalid_argument("Etcd 地址和服务列表不能为空");
    }
    std::unordered_set<std::string> uniqueNames;
    for (const auto& name : serviceNames) {
        if (name.empty() || name.find('/') != std::string::npos || !uniqueNames.insert(name).second) {
            ERR("服务发现名称不合法或重复: {}", name);
            throw std::invalid_argument("服务名称不能为空、重复或包含路径分隔符");
        }
    }
    _etcdAddress = std::move(etcdAddress);
    _serviceNames = std::move(serviceNames);
    INF("配置 Etcd 地址: {}，监控服务数: {}", _etcdAddress, _serviceNames.size());
    return *this;
}

std::shared_ptr<GatewayServer> GatewayServerBuilder::build() {
    INF("{}", "开始构建网关服务器");
    if (_server) {
        if (!_server->start()) {
            throw std::runtime_error("已构建的网关服务器重新启动失败");
        }
        INF("{}", "复用已经构建的网关服务器");
        return _server;
    }
    try {
        _serviceChannels = std::make_shared<biterpc::SvcChannels>();
        _serviceWatcher = createServiceWatcher(_etcdAddress, _serviceNames, _serviceChannels);
        _server = std::make_shared<GatewayServer>(_address, _port);
        _server->setServiceDiscovery(_etcdAddress, _serviceNames, _serviceWatcher);

        auto serviceImpl = std::make_unique<GatewayServiceImpl>(_serviceChannels, _serviceWatcher);
        auto httpServer = std::make_unique<httplib::Server>();
        httpServer->set_read_timeout(HTTP_TIMEOUT_SECONDS, 0);
        httpServer->set_write_timeout(HTTP_TIMEOUT_SECONDS, 0);
        // 使用 SO_REUSEADDR 便于停服后重启，不开启默认的 SO_REUSEPORT，避免两个网关共享同一端口。
        httpServer->set_socket_options([](socket_t socket) {
            const int enabled = 1;
            if (::setsockopt(socket, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled)) != 0) {
                WRN("{}", "设置网关 SO_REUSEADDR 失败");
            }
        });
        _server->setServer(std::move(httpServer));
        _server->setServiceImpl(std::move(serviceImpl));
        _server->bindRoutes();
        if (!_server->start()) {
            throw std::runtime_error("网关 HTTP 启动失败: " + _address + ":" + std::to_string(_port));
        }
        // 成功后只由服务器、接口和监控回调持有运行组件；Builder 保留服务器和配置供重复 build 使用。
        _serviceWatcher.reset();
        _serviceChannels.reset();
        INF("{}", "网关服务器构建完成");
        return _server;
    } catch (...) {
        _server.reset();
        _serviceWatcher.reset();
        _serviceChannels.reset();
        ERR("{}", "网关构建失败，已清理本次构建结果");
        throw;
    }
}

}  // namespace GatewayService
