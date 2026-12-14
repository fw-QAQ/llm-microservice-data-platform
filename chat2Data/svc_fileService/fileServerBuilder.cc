#include <utility>

#include <bite_scaffold/etcd.h>
#include <bite_scaffold/log.h>
#include <bite_scaffold/rpc.h>

#include "errorHandler.h"
#include "fileBusiness.h"
#include "fileData.h"
#include "fileServer.h"
#include "fileServerBuilder.h"
#include "fileServiceImpl.h"
#include "worksheetData.h"

namespace fileService {

FileServerBuilder& FileServerBuilder::setMysqlConfig(const biteodb::mysql_settings& config) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
    _mysqlConfig = config;
    return *this;
}

FileServerBuilder& FileServerBuilder::setRedisConfig(const biteredis::redis_settings& config) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
    _redisConfig = config;
    return *this;
}

FileServerBuilder& FileServerBuilder::setFastDFSConfig(const bitefdfs::fdfs_settings& config) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
    _fdfsConfig = config;
    return *this;
}

FileServerBuilder& FileServerBuilder::setPort(int port) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
    _port = port;
    return *this;
}

FileServerBuilder& FileServerBuilder::setRegisterCenterConfig(const RegisterCenterConfig& config) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
    _registerConfig = config;
    return *this;
}

FileServerBuilder& FileServerBuilder::setEtcdAddr(const std::string& etcdAddr) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
    _etcdAddr = etcdAddr;
    return *this;
}

FileServerBuilder& FileServerBuilder::setWatchServices(const std::vector<std::string>& serviceNames) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
    _watchServices = serviceNames;
    return *this;
}

FileServerBuilder& FileServerBuilder::setDependencyServices(const std::string& userService,
                                                            const std::string& excelService) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
    _userServiceName = userService;
    _excelServiceName = excelService;
    return *this;
}

FileServerBuilder& FileServerBuilder::setDatabaseServiceName(const std::string& serviceName) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
    _dbServiceName = serviceName;
    return *this;
}

FileServerBuilder& FileServerBuilder::setBusinessLimits(std::size_t maxFileBytes, int rpcTimeoutMs) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
    _maxFileBytes = maxFileBytes;
    _rpcTimeoutMs = rpcTimeoutMs;
    return *this;
}

std::shared_ptr<FileServer> FileServerBuilder::build() {
    if (_builtServer) {
        return _builtServer;
    }
    if (_port < 0 || _port > 65535) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }

    //1.复用工厂配置检查，数据层共享连接池，构建时不自动执行任何建表 SQL
    auto database = biteodb::DBFactory::mysql(_mysqlConfig);
    auto redis = biteredis::RedisFactory::create(_redisConfig);
    auto fileData = std::make_shared<FileData>(database, redis);
    auto worksheetData = std::make_shared<WorksheetData>(database, redis);
    auto channels = std::make_shared<biterpc::SvcChannels>();
    for (const auto& serviceName : _watchServices) {
        channels->setWatch(serviceName);
    }
    auto business = std::make_shared<FileBusiness>(fileData, worksheetData, channels,
        _userServiceName, _excelServiceName, _maxFileBytes, _rpcTimeoutMs, _dbServiceName);

    //2.启动前初始化进程级 SDK，失败交给项目异常，局部服务器负责已完成阶段的回收
    auto server = std::make_shared<FileServer>();
    try {
        bitefdfs::FDFSClient::init(_fdfsConfig);
        server->_fastDfsInitialized = true;
    } catch (const std::exception& error) {
        ERR("初始化文件服务FastDFS失败: reason={}", error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_FDFS_ERROR);
    }

    //3.智能指针保护构造阶段；工厂签名接收所有权，release 后仅保留借用指针建立别名引用
    auto service = std::make_unique<FileServiceImpl>(business);
    auto* servicePointer = service.get();
    auto rpcServer = biterpc::RpcServerFactory::create(_port, service.release());
    if (!rpcServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_START_ERROR);
    }
    server->_server = rpcServer;
    server->_serviceImpl = std::shared_ptr<FileServiceImpl>(rpcServer, servicePointer);

    //4.发现回调只捕获信道管理器，不能捕获短生命周期的构建器
    try {
        auto online = [channels](std::string name, std::string address) {
            channels->addNode(name, address);
        };
        auto offline = [channels](std::string name, std::string address) {
            channels->delNode(name, address);
        };
        server->_serviceWatcher = std::make_shared<bitesvc::SvcWatcher>(
            _etcdAddr, std::move(online), std::move(offline));
        if (!server->_serviceWatcher->watch()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_REGISTER_ERROR);
        }

        //5.监听成功后才注册，租约由服务器持有，构建器不承担服务器存活前提
        server->_serviceProvider = std::make_shared<bitesvc::SvcProvider>(
            _registerConfig._etcdAddr, _registerConfig._serviceName, _registerConfig._serviceAddr);
        if (!server->_serviceProvider->registry()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_REGISTER_ERROR);
        }
    } catch (const chat2Data::Chat2DataException&) {
        throw;
    } catch (const std::exception& error) {
        ERR("文件服务发现或注册失败: reason={}", error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_REGISTER_ERROR);
    }

    //6.仅成功后记住实例，失败不会遗留仍监听的局部服务器
    _builtServer = server;
    INF("文件服务构建完成: port={}, service={}, address={}", server->getPort(),
        _registerConfig._serviceName, _registerConfig._serviceAddr);
    return server;
}

}  // namespace fileService
