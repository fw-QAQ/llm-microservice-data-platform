#pragma once

#include <memory>

namespace bitesvc { class SvcProvider; class SvcWatcher; }
namespace brpc { class Server; }

namespace fileService {

class FileServiceImpl;

class FileServer {
public:
    /** @brief 创建文件服务器对象，供构建器配置并启动文件 RPC 服务；此时尚未监听端口。 */
    FileServer();
    /**
     * @brief 关闭文件服务器，等待正在处理的文件请求结束后释放服务资源。
     * @note 先停止 RPC 并等待请求结束，再停止服务发现、释放组件，最后回收进程级 FastDFS 资源。
     */
    ~FileServer() noexcept;
    FileServer(const FileServer&) = delete;
    FileServer& operator=(const FileServer&) = delete;

    /**
     * @brief 检查构建好的文件服务是否已经启动，供主流程确认能够接收文件请求。
     * @note 服务器在 build 中完成监听，本方法检查状态后直接返回；尚未运行抛 FILE_SERVER_NOT_RUNNING。
     */
    void start();
    /** @brief 查询文件服务是否正在监听端口，供主线程检查服务运行状态。 */
    bool isRunning() const;
    /** @brief 获取文件服务实际监听的端口，供启动日志和使用系统分配端口的测试确认服务地址。 */
    int getPort() const;

private:
    friend class FileServerBuilder;
    std::shared_ptr<bitesvc::SvcProvider> _serviceProvider;  // 服务注册和租约续租。
    std::shared_ptr<bitesvc::SvcWatcher> _serviceWatcher;  // 服务发现，回调持有信道管理器。
    std::shared_ptr<FileServiceImpl> _serviceImpl;  // 与 RPC 共用控制块的别名，不单独释放接口。
    std::shared_ptr<brpc::Server> _server;  // 已接管 RPC 接口所有权的服务器。
    bool _fastDfsInitialized = false;  // 本实例是否负责配对销毁进程级 FastDFS 客户端。
};

}  // namespace fileService
