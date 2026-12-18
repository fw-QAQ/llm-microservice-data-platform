#include <exception>
#include <stdexcept>

#include <bite_scaffold/etcd.h>
#include <bite_scaffold/log.h>
#include <bite_scaffold/rpc.h>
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

        //2.成员逆序释放服务器控制块引用，由 brpc 删除接口、释放业务并排空邮件，最后释放注册续租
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

    //2.业务先初始化 CURL 和工作队列，启动工作线程后再监听，保证第一条 RPC 就能接收任务
    auto server = std::make_shared<NotifyServer>();
    auto notifyBusiness = std::make_shared<NotifyBusiness>(_mailSettings, _queueCapacity);
    notifyBusiness->start();

    //3.用 new 创建接口后立即移交工厂，绑定或监听失败也由工厂回收，不在此重复 delete
    auto* serviceImpl = new NotifyServiceImpl(notifyBusiness);
    auto rpcServer = biterpc::RpcServerFactory::create(_port, serviceImpl);
    if (!rpcServer) {
        throw std::runtime_error("启动通知 RPC 监听失败");
    }
    server->_server = rpcServer;
    // 别名指针与服务器共用控制块，brpc 是接口唯一的删除者。
    server->_serviceImpl = std::shared_ptr<NotifyServiceImpl>(rpcServer, serviceImpl);

    //4.监听成功后才注册，服务器持有续租对象，注册异常时停止 RPC 并排空邮件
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
