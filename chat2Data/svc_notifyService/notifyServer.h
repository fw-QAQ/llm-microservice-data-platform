#pragma once

#include <cstddef>
#include <memory>
#include <string>

#include "emailSender.h"

namespace bitesvc { class SvcProvider; }
namespace brpc { class Server; }

namespace notifyService {

class NotifyServiceImpl;

/** @brief 管理者提供的服务注册配置，构建器原样传给脚手架。 */
struct RegisterCenterConfig {
    std::string _etcdAddr;  // 服务注册中心地址。
    std::string _serviceName;  // 注册服务名，默认 NotifyService，与调用方监控名一致。
    std::string _serviceAddr;  // 公布给内部调用方的 host:port 地址。
};

/** @brief 由主线程管理生命周期；接口持有业务对象，析构时按 RPC、邮件任务、注册续租顺序回收。 */
class NotifyServer {
public:
    /** @brief 创建空服务器，仅用于构建器填充；未完成 build 时不可 start。 */
    NotifyServer();
    /** @brief 等待 RPC 结束、排空邮件任务再释放组件，不向外抛出异常。 */
    ~NotifyServer() noexcept;
    NotifyServer(const NotifyServer&) = delete;
    NotifyServer& operator=(const NotifyServer&) = delete;

    /** @brief 确认构建器已经启动 RPC 监听，非阻塞返回；尚未监听或已经停止时抛出 std::logic_error。 */
    void start();
    /** @brief 返回 RPC 是否正在监听，供主线程等待退出信号时检查；不注册信号处理函数。 */
    bool isRunning() const;
    /** @brief 返回实际监听端口，便于端口 0 的本机集成测试。 */
    int getPort() const;

private:
    friend class NotifyServerBuilder;

    std::shared_ptr<bitesvc::SvcProvider> _serviceProvider;  // 注册续租对象，生命周期由服务器持有。
    std::shared_ptr<NotifyServiceImpl> _serviceImpl;  // 别名引用，共享服务器控制块，不单独删除接口。
    std::shared_ptr<brpc::Server> _server;  // 工厂创建的服务器，由 brpc 删除接口并触发业务排空邮件。
};

class NotifyServerBuilder {
public:
    /** @brief 保存监听端口，范围 0~65535；0 由系统分配，生产使用 9002。 */
    NotifyServerBuilder& setPort(int port);
    /** @brief 保存管理者提供的注册配置，不校验其内容；注册在 build 最后执行，Etcd 须预先就绪。 */
    NotifyServerBuilder& setRegisterCenterConfig(const RegisterCenterConfig& config);
    /** @brief 保存管理者提供的 SMTP 配置，发送时由 libcurl 处理；授权码不写日志。 */
    NotifyServerBuilder& setMailConfig(const mail_settings& settings);
    /** @brief 保存等待队列容量，必须大于零，默认 1024。 */
    NotifyServerBuilder& setQueueCapacity(std::size_t capacity);
    /**
     * @brief 创建业务、接口、brpc 监听及注册续租，返回已监听服务器；每个构建器仅构建一个实例。
     * @throws std::exception 配置无效、启动或注册失败；已创建组件通过服务器析构回收。
     * @note 须先初始化 bitelog；通知服务无下游依赖，不启动服务发现；不与网关交互。
     */
    std::shared_ptr<NotifyServer> build();

private:
    int _port = 9002;  // RPC 监听端口。
    std::size_t _queueCapacity = 1024;  // 等待邮件任务的最大数量。
    RegisterCenterConfig _registerConfig;  // Etcd 地址、名称和对外地址。
    mail_settings _mailSettings;  // SMTP 认证及发送配置。
    std::shared_ptr<NotifyServer> _builtServer;  // 成功构建后复用，防止重复监听或注册。
};

}  // namespace notifyService
