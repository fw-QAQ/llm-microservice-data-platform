#include <exception>
#include <stdexcept>

#include <bite_scaffold/etcd.h>
#include <bite_scaffold/log.h>
#include <brpc/server.h>

#include "notifyBusiness.h"
#include "notifyServer.h"
#include "notifyServiceImpl.h"

namespace notifyService {
namespace {

static constexpr int MAX_PORT = 65535;

}  // namespace

NotifyServer::NotifyServer() = default;

NotifyServer::~NotifyServer() noexcept {
    try {
        //1.先结束在途 RPC，保证接口及业务对象在请求执行期间存活；构建失败也走此路径
        if (_server) {
            _server->Stop(0);
            _server->Join();
        }

        //2.成员按声明逆序释放：先销毁 brpc，再由接口释放业务、排空邮件，最后释放注册续租
    } catch (...) {
        std::terminate();
    }
}

void NotifyServer::start() {
    //1.构建器已经完成监听，主线程只确认状态；信号注册和等待循环统一放在 main 中
    if (!isRunning()) {
        throw std::logic_error("通知 RPC 尚未监听或已经停止");
    }
}

bool NotifyServer::isRunning() const {
    return _server && _server->status() == brpc::Server::RUNNING;
}

int NotifyServer::getPort() const {
    return _server ? _server->listen_address().port : 0;
}

NotifyServerBuilder& NotifyServerBuilder::setPort(int port) {
    if (_builtServer) {
        throw std::logic_error("通知服务器构建完成后不能修改配置");
    }
    _port = port;
    return *this;
}

NotifyServerBuilder& NotifyServerBuilder::setRegisterCenterConfig(const RegisterCenterConfig& config) {
    if (_builtServer) {
        throw std::logic_error("通知服务器构建完成后不能修改配置");
    }
    _registerConfig = config;
    return *this;
}

NotifyServerBuilder& NotifyServerBuilder::setMailConfig(const mail_settings& settings) {
    if (_builtServer) {
        throw std::logic_error("通知服务器构建完成后不能修改配置");
    }
    _mailSettings = settings;
    return *this;
}

NotifyServerBuilder& NotifyServerBuilder::setQueueCapacity(std::size_t capacity) {
    if (_builtServer) {
        throw std::logic_error("通知服务器构建完成后不能修改配置");
    }
    _queueCapacity = capacity;
    return *this;
}

std::shared_ptr<NotifyServer> NotifyServerBuilder::build() {
    if (_builtServer) {
        return _builtServer;
    }
    //1.检查监听端口，SMTP 和队列容量交给各自组件负责；注册配置直接使用管理者提供的值
    if (_port < 0 || _port > MAX_PORT) {
        throw std::invalid_argument("通知 RPC 端口必须在 0~65535 范围内");
    }

    //2.先初始化 CURL 和工作队列；构建失败时 server 的析构会按 RPC、队列顺序清理
    auto server = std::make_shared<NotifyServer>();
    auto notifyBusiness = std::make_shared<NotifyBusiness>(_mailSettings, _queueCapacity);
    server->_serviceImpl = std::make_shared<NotifyServiceImpl>(notifyBusiness);
    server->_server = std::make_shared<brpc::Server>();
    // 脚手架工厂要求裸指针转移所有权；这里直接调用 brpc 专用接口，以智能指针持有接口对象。
    // SERVER_DOESNT_OWN_SERVICE 表示 brpc 只借用，成员声明顺序保证 brpc 比接口先销毁。
    if (server->_server->AddService(server->_serviceImpl.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        throw std::runtime_error("绑定通知 RPC 接口失败");
    }
    notifyBusiness->start();

    //3.禁用内置调试页面，监听成功后才向注册中心公布服务
    // 从服务器已有选项复制，沿用其持有的默认消息工厂，避免旧版 brpc 在覆盖选项时泄漏该工厂。
    brpc::ServerOptions options(server->_server->options());
    options.has_builtin_services = false;
    // num_threads <= 0 表示沿用进程共享的 bthread 配置，避免启动时尝试降低已有工作线程数量。
    options.num_threads = 0;
    if (server->_server->Start(_port, &options) != 0) {
        throw std::runtime_error("启动通知 RPC 监听失败");
    }
    server->_serviceProvider = std::make_shared<bitesvc::SvcProvider>(
        _registerConfig._etcdAddr, _registerConfig._serviceName, _registerConfig._serviceAddr);
    if (!server->_serviceProvider->registry()) {
        throw std::runtime_error("注册通知 RPC 服务失败");
    }
    _builtServer = server;
    INF("通知服务构建完成: port={}, service={}, address={}", server->getPort(),
        _registerConfig._serviceName, _registerConfig._serviceAddr);
    return server;
}

}  // namespace notifyService
