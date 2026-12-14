#pragma once

#include <memory>
#include <mutex>

namespace bitesvc { class SvcProvider; class SvcWatcher; }
namespace brpc { class Server; }

namespace databaseService {
class DBBusiness;
class DBServiceImpl;

// 管理数据库服务从监听到退出的资源。先让请求处理完，再关闭它们使用的数据库和文件客户端。
class DBServer {
public:
    /** @brief 创建未启动的服务器，由 DBServerBuilder 注入依赖并完成监听。 */
    DBServer();
    /** @brief 调用 stop 完整回收运行资源，析构不传播异常。 */
    ~DBServer();
    /** @brief 检查 build() 启动的 RPC 是否仍在运行，未运行时抛 DB_SERVER_NOT_RUNNING。 */
    void start();
    /** @brief 停止并等待在途请求，回收业务和服务发现，最后释放 FastDFS；重复调用安全。 */
    void stop();
    /** @brief 查询实际监听状态，不发送日志或网络请求。 */
    bool isRunning() const;
    /** @brief 返回实际监听端口，未创建 RPC 时返回 0。 */
    int getPort() const;
    DBServer(const DBServer&) = delete;
    DBServer& operator=(const DBServer&) = delete;

private:
    friend class DBServerBuilder;
    mutable std::mutex _mutex;  // 串行化停止和运行状态读取。
    std::shared_ptr<bitesvc::SvcProvider> _provider;  // 服务注册及租约。
    std::shared_ptr<bitesvc::SvcWatcher> _watcher;  // 服务发现，回调仅持有信道管理器。
    std::shared_ptr<DBBusiness> _business;  // 扫描线程和数据库资源的所有者。
    std::shared_ptr<DBServiceImpl> _serviceImpl;  // 指向 RPC 接口，与 _server 共享所有权，避免单独释放同一个接口。
    std::shared_ptr<brpc::Server> _server;  // 真正拥有接口并等待请求完成的 RPC 服务器。
    bool _fastDfsInitialized = false;  // true 表示需要释放已初始化的 SDK，false 表示尚未初始化或已经释放。
};

}  // namespace databaseService
