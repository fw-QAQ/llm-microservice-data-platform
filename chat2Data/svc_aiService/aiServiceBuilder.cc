#include <utility>

#include <bite_scaffold/etcd.h>
#include <bite_scaffold/log.h>
#include <bite_scaffold/rpc.h>

#include "errorHandler.h"
#include "aiBusiness.h"
#include "chatSessionData.h"
#include "chatSessionMgr.h"
#include "fileData.h"
#include "aiServer.h"
#include "aiServiceBuilder.h"
#include "aiServiceImpl.h"

namespace aiService {

AIServiceBuilder& AIServiceBuilder::setMysqlConfig(const biteodb::mysql_settings& config) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::AI_INVALID_ARGUMENT);
    }
    _mysqlConfig = config;
    return *this;
}

AIServiceBuilder& AIServiceBuilder::setRedisConfig(const biteredis::redis_settings& config) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::AI_INVALID_ARGUMENT);
    }
    _redisConfig = config;
    return *this;
}

AIServiceBuilder& AIServiceBuilder::setChatSDKConfig(const std::string& path,
    const std::vector<std::shared_ptr<ai_chat_sdk::Config>>& models) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::AI_INVALID_ARGUMENT);
    }
    _path = path;
    _models = models;
    return *this;
}

AIServiceBuilder& AIServiceBuilder::setPort(int port) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::AI_INVALID_ARGUMENT);
    }
    _port = port;
    return *this;
}

AIServiceBuilder& AIServiceBuilder::setRegisterCenterConfig(const RegisterCenterConfig& config) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::AI_INVALID_ARGUMENT);
    }
    _registerConfig = config;
    return *this;
}

AIServiceBuilder& AIServiceBuilder::setEtcdAddr(const std::string& etcdAddr) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::AI_INVALID_ARGUMENT);
    }
    _etcdAddr = etcdAddr;
    return *this;
}

AIServiceBuilder& AIServiceBuilder::setWatchServices(const std::vector<std::string>& serviceNames) {
    if (_builtServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::AI_INVALID_ARGUMENT);
    }
    _watchServices = serviceNames;
    return *this;
}

std::shared_ptr<AIServiceServer> AIServiceBuilder::build() {
    if (_builtServer) {
        return _builtServer;
    }
    if (_port < 0 || _port > 65535) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::AI_INVALID_ARGUMENT);
    }

    //1.共享 MySQL 和 Redis 连接池。建表 SQL 由部署时执行，启动过程不修改业务表结构。
    std::shared_ptr<odb::database> database = biteodb::DBFactory::mysql(_mysqlConfig);
    std::shared_ptr<sw::redis::Redis> redis = biteredis::RedisFactory::create(_redisConfig);
    std::shared_ptr<ChatSessionData> data = std::make_shared<ChatSessionData>(database, redis);
    std::shared_ptr<fileService::FileData> files = std::make_shared<fileService::FileData>(database, redis);
    std::shared_ptr<ChatSessionMgr> sessions = std::make_shared<ChatSessionMgr>(data, files);
    std::shared_ptr<biterpc::SvcChannels> channels = std::make_shared<biterpc::SvcChannels>();
    for (const std::string& name : _watchServices) {
        channels->setWatch(name);
    }

    //2.日志已由主程序初始化。仅本服务启用短 ID，SQLite、MySQL 和文件表使用同一个聊天 ID。
    std::shared_ptr<ai_chat_sdk::ChatSDK> sdk;
    try {
        if (_path.empty()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::AI_INVALID_ARGUMENT);
        }
        sdk = std::make_shared<ai_chat_sdk::ChatSDK>(_path, ai_chat_sdk::SessionIdFormat::COMPACT);
        if (!sdk->initModels(_models)) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::AI_SDK_INIT_ERROR);
        }
    } catch (const chat2Data::Chat2DataException&) {
        throw;
    } catch (const std::exception&) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::AI_SDK_INIT_ERROR);
    }
    std::shared_ptr<AIBusiness> business = std::make_shared<AIBusiness>(sdk, sessions, channels);
    std::shared_ptr<AIServiceServer> server = std::make_shared<AIServiceServer>();

    //3.智能指针保护构造阶段；工厂签名接收所有权，release 后仅保留借用指针建立别名引用
    std::unique_ptr<AIServiceImpl> service = std::make_unique<AIServiceImpl>(business);
    AIServiceImpl* servicePointer = service.get();
    std::shared_ptr<brpc::Server> rpcServer = biterpc::RpcServerFactory::create(_port, service.release());
    if (!rpcServer) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::AI_RPC_START_ERROR);
    }
    server->_server = rpcServer;
    server->_serviceImpl = std::shared_ptr<AIServiceImpl>(rpcServer, servicePointer);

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
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::AI_REGISTER_ERROR);
        }

        //5.监听成功后才注册，租约由服务器持有，构建器不承担服务器存活前提
        server->_serviceProvider = std::make_shared<bitesvc::SvcProvider>(
            _registerConfig._etcdAddr, _registerConfig._serviceName, _registerConfig._serviceAddr);
        if (!server->_serviceProvider->registry()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::AI_REGISTER_ERROR);
        }
    } catch (const chat2Data::Chat2DataException&) {
        throw;
    } catch (const std::exception& error) {
        ERR("AI 服务发现或注册失败: reason={}", error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::AI_REGISTER_ERROR);
    }

    //6.仅成功后记住实例，失败不会遗留仍监听的局部服务器
    _builtServer = server;
    INF("AI 服务构建完成: port={}, service={}, address={}", server->getPort(),
        _registerConfig._serviceName, _registerConfig._serviceAddr);
    return server;
}

}  // namespace aiService
