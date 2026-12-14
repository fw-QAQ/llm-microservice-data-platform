#include <utility>

#include <bite_scaffold/etcd.h>
#include <bite_scaffold/log.h>
#include <bite_scaffold/rpc.h>

#include "dbBusiness.h"
#include "dbServer.h"
#include "dbServerBuilder.h"
#include "dbServiceImpl.h"
#include "errorHandler.h"

namespace databaseService {

DBServerBuilder& DBServerBuilder::setMysqlConfig(const MySQLConfig& config) {
    // 以下配置只在 build() 前生效。服务启动后拒绝修改，避免配置看似更新，运行中的组件仍使用旧值。
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    _mysql = config;
    return *this;
}

DBServerBuilder& DBServerBuilder::setFastDFSConfig(const bitefdfs::fdfs_settings& config) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    _fastDfs = config;
    return *this;
}

DBServerBuilder& DBServerBuilder::setPort(int port) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    _port = port;
    return *this;
}

DBServerBuilder& DBServerBuilder::setRegisterCenterConfig(const RegisterCenterConfig& config) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    _registry = config;
    return *this;
}

DBServerBuilder& DBServerBuilder::setEtcdAddr(const std::string& address) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    _etcdAddr = address;
    return *this;
}

DBServerBuilder& DBServerBuilder::setWatchServices(const std::vector<std::string>& services) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    _services = services;
    return *this;
}

DBServerBuilder& DBServerBuilder::setDependencyServices(const std::string& fileService,
    const std::string& userService) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    _fileService = fileService;
    _userService = userService;
    return *this;
}

DBServerBuilder& DBServerBuilder::setBusinessConfig(const std::string& sqliteDirectory, int rpcTimeoutMs) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    _sqliteDirectory = sqliteDirectory;
    _rpcTimeoutMs = rpcTimeoutMs;
    return *this;
}

std::shared_ptr<DBServer> DBServerBuilder::build() {
    // 同一构建器重复调用 build() 时复用已启动的服务，避免再次监听端口或启动清理线程。
    if (_builtServer) {
        return _builtServer;
    }
    if (_port < 0 || _port > 65535) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    //1.先登记要关注的依赖服务名。发现节点后，用户校验和文件查询都从同一个信道管理器取地址
    const std::shared_ptr<DBServer> server = std::make_shared<DBServer>();
    const std::shared_ptr<biterpc::SvcChannels> channels = std::make_shared<biterpc::SvcChannels>();
    for (const std::string& service : _services) {
        channels->setWatch(service);
    }
    server->_business = std::make_shared<DBBusiness>(std::make_shared<DBConnMgr>(), channels, _mysql,
        _sqliteDirectory, _fileService, _userService, _rpcTimeoutMs);
    //2.监听前先准备 SQLite 下载客户端和 Excel 默认连接。后续启动失败时，局部 server 析构会回收已建资源
    try {
        bitefdfs::FDFSClient::init(_fastDfs);
        server->_fastDfsInitialized = true;
    } catch (const std::exception& error) {
        ERR("数据库服务初始化 FastDFS 失败: reason={}", error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_LOCAL_FILE_ERROR);
    }
    server->_business->initializeDefaultConnection();
    std::unique_ptr<DBServiceImpl> service = std::make_unique<DBServiceImpl>(server->_business);
    // 工厂接管接口的释放责任。先记下接口地址，调用 release() 后原智能指针就不再持有它。
    DBServiceImpl* servicePointer = service.get();
    server->_server = biterpc::RpcServerFactory::create(_port, service.release());
    if (!server->_server) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_RPC_START_ERROR);
    }
    // 这个 shared_ptr 指向接口，但和 RPC 服务器共用引用计数，避免两边各自删除同一个接口。
    server->_serviceImpl = std::shared_ptr<DBServiceImpl>(server->_server, servicePointer);
    server->_business->startCleanup();
    //3.监听成功后先订阅依赖节点变化，再向注册中心公布自身地址，避免其他服务过早发来请求
    try {
        // 构建器可能先于服务销毁。回调按值保存 channels，让节点变化时仍能更新可用地址。
        server->_watcher = std::make_shared<bitesvc::SvcWatcher>(_etcdAddr,
            [channels](std::string name, std::string address) { channels->addNode(name, address); },
            [channels](std::string name, std::string address) { channels->delNode(name, address); });
        if (!server->_watcher->watch()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_REGISTER_ERROR);
        }
        server->_provider = std::make_shared<bitesvc::SvcProvider>(
            _registry._etcdAddr, _registry._serviceName, _registry._serviceAddr);
        if (!server->_provider->registry()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_REGISTER_ERROR);
        }
    } catch (const chat2Data::Chat2DataException&) {
        throw;
    } catch (const std::exception& error) {
        ERR("数据库服务注册或发现失败: reason={}", error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_REGISTER_ERROR);
    }
    // 所有步骤成功后才缓存实例，避免下一次 build() 取到启动未完成的服务。
    _builtServer = server;
    INF("数据库服务构建完成: port={}, service={}, address={}", server->getPort(),
        _registry._serviceName, _registry._serviceAddr);
    return server;
}

}  // namespace databaseService
