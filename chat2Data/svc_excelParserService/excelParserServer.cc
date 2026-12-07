#include <exception>

#include <bite_scaffold/etcd.h>
#include <bite_scaffold/fdfs.h>
#include <bite_scaffold/log.h>
#include <bite_scaffold/rpc.h>
#include <brpc/server.h>

#include "errorHandler.h"
#include "excelParserBusiness.h"
#include "excelParserServer.h"
#include "excelParserServiceImpl.h"

namespace excelParserService {

ExcelParserServer::ExcelParserServer() = default;

ExcelParserServer::~ExcelParserServer() noexcept {
    //1.先停止监听并等在途请求结束，构建失败时也按此路径回收已创建的服务器
    if (_server) {
        _server->Stop(0);
        _server->Join();
    }
    //2.全部调用结束后释放接口、业务及注册续租，再销毁它们使用的全局下载客户端
    _serviceImpl.reset();
    _server.reset();
    _serviceProvider.reset();
    if (_fastDfsInitialized) {
        bitefdfs::FDFSClient::destroy();
    }
}

void ExcelParserServer::start() {
    if (!isRunning()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_SERVER_NOT_RUNNING);
    }
}

bool ExcelParserServer::isRunning() const {
    return _server && _server->status() == brpc::Server::RUNNING;
}

int ExcelParserServer::getPort() const {
    return _server ? _server->listen_address().port : 0;
}

ExcelParserServerBuilder& ExcelParserServerBuilder::setPort(int port) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
    }
    _port = port;
    return *this;
}

ExcelParserServerBuilder& ExcelParserServerBuilder::setRegisterCenterConfig(const RegisterCenterConfig& config) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
    }
    _registerConfig = config;
    return *this;
}

ExcelParserServerBuilder& ExcelParserServerBuilder::setTempDirectory(const std::string& directory) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
    }
    _tempDirectory = directory;
    return *this;
}

ExcelParserServerBuilder& ExcelParserServerBuilder::setFastDFSConfig(const FastDFSConfig& config) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
    }
    _fastDfsConfig = config;
    return *this;
}

std::shared_ptr<ExcelParserServer> ExcelParserServerBuilder::build() {
    if (_builtServer) {
        return _builtServer;
    }
    static constexpr int MAX_PORT = 65535;
    if (_port < 0 || _port > MAX_PORT) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
    }

    //1.业务不初始化客户端；本进程只构建一个 Excel 服务器，配置校验由脚手架负责
    auto server = std::make_shared<ExcelParserServer>();
    bitefdfs::fdfs_settings settings;
    settings.trackers = _fastDfsConfig._trackers;
    settings.connect_timeout = _fastDfsConfig._connectTimeout;
    settings.network_timeout = _fastDfsConfig._networkTimeout;
    bitefdfs::FDFSClient::init(settings);
    server->_fastDfsInitialized = true;
    auto business = std::make_shared<ExcelParserBusiness>(_tempDirectory);

    //2.按脚手架约定用 new 创建接口，工厂调用后不再由调用方 delete，失败也由工厂回收
    auto* serviceImpl = new ExcelParserServiceImpl(business);
    auto rpcServer = biterpc::RpcServerFactory::create(_port, serviceImpl);
    if (!rpcServer) {
        ERR("启动 Excel 解析 RPC 失败: port={}", _port);
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_RPC_START_ERROR);
    }
    server->_server = rpcServer;
    // 别名 shared_ptr 共用服务器控制块，接口只由 brpc 删除，不单独建立所有权。
    server->_serviceImpl = std::shared_ptr<ExcelParserServiceImpl>(rpcServer, serviceImpl);

    //3.监听成功后才注册，服务器持有租约；注册异常时局部服务器析构停止监听
    try {
        server->_serviceProvider = std::make_shared<bitesvc::SvcProvider>(
            _registerConfig._etcdAddr, _registerConfig._serviceName, _registerConfig._serviceAddr);
        if (!server->_serviceProvider->registry()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_REGISTER_ERROR);
        }
    } catch (const chat2Data::Chat2DataException&) {
        throw;
    } catch (const std::exception& error) {
        ERR("注册 Excel 解析服务失败: service={}, reason={}", _registerConfig._serviceName, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_REGISTER_ERROR);
    }
    _builtServer = server;
    INF("Excel 解析服务构建完成: port={}, service={}, address={}", server->getPort(),
        _registerConfig._serviceName, _registerConfig._serviceAddr);
    return server;
}

}  // namespace excelParserService
