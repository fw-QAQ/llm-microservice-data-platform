#pragma once

#include <memory>

namespace bitesvc { class SvcProvider; class SvcWatcher; }
namespace brpc { class Server; }

namespace aiService {

class AIServiceImpl;

// 持有注册租约和服务发现对象，等待所有在途请求结束后才销毁业务组件。
class AIServiceServer {
public:
    /** @brief 创建AI 服务器对象，供构建器配置并启动AI RPC 服务；此时尚未监听端口。 */
    AIServiceServer();
    /**
     * @brief 关闭AI 服务器，等待正在处理的AI 请求结束后释放服务资源。
     * @note 先停止 RPC 并等待请求结束，再停止服务发现并释放组件。
     */
    ~AIServiceServer() noexcept;
    AIServiceServer(const AIServiceServer&) = delete;
    AIServiceServer& operator=(const AIServiceServer&) = delete;

    /**
     * @brief 检查构建好的AI 服务是否已经启动，供主流程确认能够接收AI 请求。
     * @note 服务器在 build 中完成监听，本方法检查状态后直接返回；尚未运行抛 AI_SERVER_NOT_RUNNING。
     */
    void start();
    /** @brief 查询AI 服务是否正在监听端口，供主线程检查服务运行状态。 */
    bool isRunning() const;
    /** @brief 获取AI 服务实际监听的端口，供启动日志和使用系统分配端口的测试确认服务地址。 */
    int getPort() const;

private:
    friend class AIServiceBuilder;
    std::shared_ptr<bitesvc::SvcProvider> _serviceProvider;  // 服务注册和租约续租。
    std::shared_ptr<bitesvc::SvcWatcher> _serviceWatcher;  // 服务发现，回调持有信道管理器。
    std::shared_ptr<AIServiceImpl> _serviceImpl;  // 与 RPC 共用控制块的别名，不单独释放接口。
    std::shared_ptr<brpc::Server> _server;  // 已接管 RPC 接口所有权的服务器。
};

}  // namespace aiService
