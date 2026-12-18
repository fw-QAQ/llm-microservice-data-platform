#pragma once

#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace biterpc {
class SvcChannels;
}

namespace bitesvc {
class SvcWatcher;
}

namespace httplib {
class Server;
}

namespace GatewayService {

class GatewayServiceImpl;

/**
 * @brief 独占 HTTP 服务器和接口实例，管理监听线程的启动、停止及回收。
 * @details Builder 在监听前完成组件注入和路由绑定；销毁前调用方应结束其他并发访问。
 */
class GatewayServer {
public:
    /**
     * @brief 保存监听地址和端口，组件由 Builder 在启动前注入。
     * @param address 非空监听地址。
     * @param port 监听端口，范围 0~65535；0 表示系统分配临时端口。
     * @note 主函数须在构建组件前完成日志初始化。
     * @throws std::invalid_argument 地址为空或端口越界。
     */
    GatewayServer(const std::string& address, int port);

    /** @brief 停止 HTTP 和服务发现，回收监听及初始化线程后释放组件，不向外抛出异常。 */
    ~GatewayServer() noexcept;

    GatewayServer(const GatewayServer&) = delete;
    GatewayServer& operator=(const GatewayServer&) = delete;

    /**
     * @brief 启动服务发现及后台 HTTP 监听；已经运行时直接返回，不重复打印运行状态。
     * @return 启动成功或已经运行返回 true，组件启动或监听失败返回 false。
     * @throws std::logic_error 尚未注入组件或尚未绑定路由。
     * @throws std::system_error 创建线程或同步操作失败。
     */
    bool start();

    /**
     * @brief 停止 HTTP 并等待已有请求结束，再停止服务发现并回收初始化线程；支持重复调用。
     * @details 由控制线程调用，不能在请求处理或服务发现回调中等待自身；返回后本轮线程已回收。
     *          停止后 start 会创建新的服务发现和信道管理器；在途回调的执行时间不受 RPC 超时限制。
     *          已完整停止时直接返回，不重复打印停止状态。
     * @throws std::system_error 同步操作失败。
     */
    void stop();

    /** @brief 查询 HTTP 是否正在监听，不输出日志；未注入服务器时返回 false。 */
    bool isRunning() const;

    /** @brief 返回最近一次成功启动使用的端口，不输出日志；首次启动前返回 0。 */
    int getPort() const;

    /**
     * @brief 委托接口实例绑定路由；停止状态下重复调用不重复注册。
     * @throws std::logic_error 组件未配置或 HTTP 服务器正在运行。
     * @throws std::exception 路由注册失败；失败后移除 HTTP 实例，防止使用部分注册的路由。
     */
    void bindRoutes();

private:
    friend class GatewayServerBuilder;

    /**
     * @brief 在路由绑定前移入 HTTP 实例的独占所有权。
     * @param server 非空且尚未运行的 HTTP 服务器。
     * @throws std::invalid_argument 实例为空。
     * @throws std::logic_error 已绑定路由或传入实例已经运行。
     */
    void setServer(std::unique_ptr<httplib::Server> server);

    /**
     * @brief 在路由绑定前移入接口实例的独占所有权。
     * @param serviceImpl 非空接口对象。
     * @throws std::invalid_argument 实例为空。
     * @throws std::logic_error 已绑定路由。
     */
    void setServiceImpl(std::unique_ptr<GatewayServiceImpl> serviceImpl);

    /**
     * @brief 在首次启动前保存服务发现配置和构建器已经创建的监控对象。
     * @param etcdAddress 后续重启时使用的 Etcd 地址。
     * @param serviceNames 后续重启时重新登记的服务名称。
     * @param serviceWatcher 非空且尚未启动的监控对象。
     * @throws std::invalid_argument 配置或监控对象为空。
     * @throws std::logic_error 已配置服务发现或已经绑定路由。
     */
    void setServiceDiscovery(std::string etcdAddress, std::vector<std::string> serviceNames,
                            std::shared_ptr<bitesvc::SvcWatcher> serviceWatcher);

    /**
     * @brief 启动本轮监控；重启时创建新的监控、信道管理器并更新接口层引用。
     * @details 调用方须持有生命周期锁，且 HTTP 尚未监听、上一轮请求已经结束。
     */
    void startServiceDiscovery();

    /** @brief 停止监控后 join 初始化线程；调用方须持有生命周期锁，且 HTTP 请求已经结束。 */
    void stopServiceDiscovery();

    std::string _address;  // HTTP 监听地址。
    int _port;  // 配置的端口；0 表示由系统分配。
    int _listeningPort;  // 最近一次成功启动的实际端口。
    std::unique_ptr<GatewayServiceImpl> _serviceImpl;  // 独占接口实例，存活时间覆盖所有 HTTP 回调。
    std::unique_ptr<httplib::Server> _httpServer;  // 独占 HTTP 实例；析构时先销毁路由，再销毁接口实例。
    std::thread _httpThread;  // 后台监听线程，在停止或析构时回收。
    std::shared_ptr<bitesvc::SvcWatcher> _serviceWatcher;  // 本轮服务发现对象；stop 停止并释放，重启时重新创建。
    std::string _etcdAddress;  // 重启服务发现所需的 Etcd 地址。
    std::vector<std::string> _serviceNames;  // 重启时重新登记的服务名称，防止沿用过期节点。
    std::thread _discoveryThread;  // 服务发现初始化线程，停止监控后 join，不使用 detach。
    bool _routesBound;  // 是否已完成路由绑定，防止重复注册及绑定后替换组件。
    mutable std::mutex _lifecycleMutex;  // 串行化组件注入、路由绑定、启停及状态查询。
};

/** @brief 保存配置和构建结果，分步组装并返回已经启动的网关。 */
class GatewayServerBuilder {
public:
    /** @brief 初始化默认 HTTP 配置、Etcd 地址和四个监控服务名称。 */
    GatewayServerBuilder();

    /**
     * @brief 在首次成功构建前配置 HTTP 监听。
     * @param address 非空监听地址。
     * @param port 端口范围 0~65535，0 表示由系统分配。
     * @return 当前构建器，支持链式配置。
     * @throws std::invalid_argument 地址为空或端口越界。
     * @throws std::logic_error 已经成功构建服务器。
     */
    GatewayServerBuilder& setHttpServer(std::string address, int port);

    /**
     * @brief 在首次成功构建前配置服务发现。
     * @param etcdAddress 非空 Etcd 地址。
     * @param serviceNames 非空服务列表；名称不能重复、为空或包含路径分隔符。
     * @param userServiceName 用户 RPC 使用的服务名，默认 userService；应与列表中的用户服务名一致。
     * @param fileServiceName 文件 RPC 使用的服务名，默认 FileService；应与列表中的文件服务名一致。
     * @param dbServiceName 数据库 RPC 使用的服务名，与监控列表中的数据库服务名一致。
     * @param aiServiceName 模型与会话操作使用的 AI 服务名称，与监控列表一致。
     * @return 当前构建器，支持链式配置。
     * @throws std::invalid_argument 配置不合法。
     * @throws std::logic_error 已经成功构建服务器。
     */
    GatewayServerBuilder& setServiceDiscovery(std::string etcdAddress, std::vector<std::string> serviceNames,
                                              std::string userServiceName = "userService",
                                              std::string fileServiceName = "FileService",
                                              std::string dbServiceName = "DataBaseService",
                                              std::string aiServiceName = "AiService");

    /**
     * @brief 分步构建服务发现、HTTP 和接口实例，绑定路由并启动服务器。
     * @return 已启动的服务器；重复构建复用同一实例，已停服的实例重新启动。
     * @details Builder 不支持并发配置或构建。SvcWatcher 在独立线程中启动，服务器 stop 或析构时停止并回收。
     * @throws std::exception 分配、组装或启动失败；首次构建失败时清理本次构建结果，允许修正配置后重试。
     */
    std::shared_ptr<GatewayServer> build();

private:
    std::string _address;  // 待构建网关的 HTTP 监听地址。
    int _port;  // 待构建网关的 HTTP 监听端口。
    std::string _etcdAddress;  // 服务发现使用的 Etcd 地址。
    std::vector<std::string> _serviceNames;  // 允许维护节点的服务名称集合。
    std::string _userServiceName;  // 用户接口获取 RPC 信道使用的名称，随配置传入接口对象。
    std::string _dbServiceName;  // 传给接口层的数据库服务名，必须与实际注册名一致。
    std::string _aiServiceName = "AiService";  // 模型、会话和文件关联共用的服务名。
    std::string _fileServiceName;  // 文件接口获取 RPC 信道使用的名称，随配置传入接口对象。
    std::shared_ptr<biterpc::SvcChannels> _serviceChannels;  // 构建期间保存信道管理器，成功后交由服务器组件持有。
    std::shared_ptr<bitesvc::SvcWatcher> _serviceWatcher;  // 构建期间保存监控对象，成功后交由服务器组件持有。
    std::shared_ptr<GatewayServer> _server;  // 保存成功构建的服务器，重复 build 时复用。
};

}  // namespace GatewayService
