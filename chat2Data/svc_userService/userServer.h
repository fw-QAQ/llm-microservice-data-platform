#pragma once

#include <memory>

namespace bitesvc { class SvcWatcher; }
namespace brpc { class Server; }

namespace userService {

class UserServiceImpl;

/**
 * @brief 持有构建器注入的 RPC 接口、服务器和服务监控对象，等待控制台退出。
 * @details 生命周期由主线程管理；构建器持有注册续租对象，须存活到本服务器退出。
 */
class UserServer {
public:
    /** @brief 等待在途 RPC 结束后停止监控并释放组件；不向外抛出异常。 */
    ~UserServer() noexcept;

    UserServer(const UserServer&) = delete;
    UserServer& operator=(const UserServer&) = delete;

    /**
     * @brief 在主线程等待 Ctrl+C 或 SIGTERM，由 brpc 停止监听并等待在途请求完成。
     * @details RPC 监听、服务发现和注册已由构建器完成；返回后结束当前服务进程。
     */
    void start();

private:
    friend class UserServerBuilder;

    /**
     * @brief 接收已完成监听和接口绑定的 RPC 对象所有权，保存接口与监控对象。
     * @param serviceImpl 与 server 共享控制块的接口别名指针，接口由 RPC 服务器负责释放。
     * @param server 工厂返回的非空且正在监听的 RPC 共享对象。
     * @param watcher 非空服务监控对象，由构建器同步完成初始化。
     * @note 仅由构建器调用，构建器已确认工厂启动成功；主函数须先完成日志初始化。
     */
    UserServer(std::shared_ptr<UserServiceImpl> serviceImpl, std::shared_ptr<brpc::Server> server,
               std::shared_ptr<bitesvc::SvcWatcher> watcher);

    std::shared_ptr<UserServiceImpl> _serviceImpl;  // 接口别名指针，与 RPC 共享所有权，不单独删除接口。
    std::shared_ptr<brpc::Server> _server;  // 工厂构建的 RPC 对象，负责最终释放接口。
    std::shared_ptr<bitesvc::SvcWatcher> _serviceWatcher;  // 服务监控对象，持有节点维护回调。
};

}  // namespace userService
