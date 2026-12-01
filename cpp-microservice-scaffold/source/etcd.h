#pragma once

#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include <etcd/Client.hpp>
#include <etcd/KeepAlive.hpp>
#include <etcd/Response.hpp>
#include <etcd/SyncClient.hpp>
#include <etcd/Watcher.hpp>

namespace bitesvc
{

// =======================
// 服务注册类
// =======================

class SvcProvider
{
public:
    using ptr = std::shared_ptr<SvcProvider>;

    SvcProvider(
        const std::string &reg_center_addr,
        const std::string &svc_name,
        const std::string &svc_addr
    );

    // 注册服务
    bool registry();

private:
    // 生成服务注册 Key
    std::string make_key();

private:
    std::string _reg_center_addr;
    std::string _instance_id;
    std::string _svc_name;
    std::string _svc_addr;

    std::shared_ptr<etcd::KeepAlive> _keepalive;
};


// =======================
// 服务发现类
// =======================

class SvcWatcher {
public:
    using ptr = std::shared_ptr<SvcWatcher>;
    using ModCallbck = std::function<void(std::string, std::string)>;

    /**
     * @brief 保存 Etcd 地址和服务上线、下线回调，不立即连接。
     * @param reg_center_addr Etcd 地址。
     * @param online_callback 收到已有节点或 PUT 事件时调用，参数为服务名和节点地址。
     * @param offline_callback 收到 DELETE 事件时调用，参数为服务名和原节点地址。
     */
    SvcWatcher(const std::string& reg_center_addr, ModCallbck&& online_callback, ModCallbck&& offline_callback);

    /** @brief 自动停止监控；销毁前调用方仍须回收自己创建的 watch 调用线程。 */
    ~SvcWatcher() noexcept;

    SvcWatcher(const SvcWatcher&) = delete;
    SvcWatcher& operator=(const SvcWatcher&) = delete;

    /**
     * @brief 完成连接、初始节点快照和异步事件监控的初始化。
     * @return 初始化成功或已经初始化返回 true；停止、初始化中重复调用或读取快照失败返回 false。
     * @details 等待连接时可由其他控制线程调用 stop 中断；单次 RPC 超时为 1 秒。
     *          stop 后不再接受启动，重新监控应创建新对象，防止停止请求被后来的启动清除。
     * @throws std::exception 客户端初始化或初始快照回调抛出异常。
     */
    bool watch();

    /**
     * @brief 请求停止连接重试，等待初始化结束，取消事件监控并等待在途回调完成。
     * @details 支持重复调用和多个控制线程并发调用；返回后不会再发起业务回调。
     *          不可在初始快照或事件回调中调用，否则会等待自身，函数会拒绝该调用。
     * @throws std::logic_error 在 watch 初始化线程或事件回调线程内调用。
     * @throws std::system_error 同步操作失败。
     */
    void stop();

private:
    /** @brief 根据 Etcd 事件分派服务回调，并隔离事件回调中的异常。 */
    void callback(const etcd::Response& resp);

    /** @brief 从 /服务名/实例标识 形式的键中获取服务名，不合规时返回空串。 */
    std::string parse_key(const std::string& key);

    /** @brief 等待连接成功或停止请求；返回 true 表示已连接，false 表示请求停止。 */
    bool waitForConnection(etcd::SyncClient& client);

    /** @brief 在状态锁保护下读取停止标志。 */
    bool isStopRequested() const;

    /** @brief 发布初始化结束状态，唤醒等待 stop 完成的控制线程。 */
    void finishStarting();

    std::string _reg_center_addr;  // Etcd 地址。
    ModCallbck _online_callback;  // 服务名、节点地址形式的上线通知。
    ModCallbck _offline_callback;  // 服务名、原节点地址形式的下线通知。
    std::shared_ptr<etcd::SyncClient> _client;  // 保持创建监控的客户端存活，直到监控及在途调用完全销毁。
    std::shared_ptr<etcd::Watcher> _watcher;  // 已发布的事件监控实例，由 stop 取出并取消。
    bool _stopRequested = false;  // 永久停止标志，防止 stop 早于 watch 时丢失停止请求。
    bool _starting = false;  // 是否正在连接、读取快照或发布监控实例。
    std::thread::id _startingThread;  // 初始化线程标识，防止初始回调调用 stop 等待自身。
    std::thread::id _callbackThread;  // 当前事件回调线程标识，防止取消时自等待。
    mutable std::mutex _stateMutex;  // 保护监控实例、停止标志及初始化、回调状态。
    std::condition_variable _stateChanged;  // 唤醒重试等待以及等待初始化退出的 stop。
    std::mutex _stopMutex;  // 串行化底层 Cancel，避免多个调用同时回收同一监控线程。
};

} // namespace bitesvc
