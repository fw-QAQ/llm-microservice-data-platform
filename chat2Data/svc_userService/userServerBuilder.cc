#include <stdexcept>
#include <utility>

#include <bite_scaffold/etcd.h>
#include <bite_scaffold/log.h>
#include <bite_scaffold/rpc.h>
#include <bite_scaffold/odb.h>
#include <bite_scaffold/redis.h>

#include "sessionData.h"
#include "sessionManager.h"
#include "userBusiness.h"
#include "userData.h"
#include "userServerBuilder.h"
#include "userServiceImpl.h"
#include "verifyCodeData.h"

namespace userService {

UserServerBuilder::UserServerBuilder() : _port(0) {
}

UserServerBuilder& UserServerBuilder::setMysqlConfig(const MysqlConfig& mysqlConfig) {
    _mysqlConfig = mysqlConfig;
    return *this;
}

UserServerBuilder& UserServerBuilder::setRedisConfig(const RedisConfig& redisConfig) {
    _redisConfig = redisConfig;
    return *this;
}

UserServerBuilder& UserServerBuilder::setPort(int port) {
    _port = port;
    return *this;
}

UserServerBuilder& UserServerBuilder::setEtcdAddr(const std::string& etcdAddr) {
    _etcdAddr = etcdAddr;
    return *this;
}

UserServerBuilder& UserServerBuilder::setRegisterCenterConfig(const RegisterCenterConfig& registerConfig) {
    _registerCenterConfig = registerConfig;
    return *this;
}

UserServerBuilder& UserServerBuilder::setWatchServices(const std::vector<std::string>& serviceNames) {
    _watchServices = serviceNames;
    return *this;
}

UserServerBuilder& UserServerBuilder::setNotifyServiceName(const std::string& serviceName) {
    _notifyServiceName = serviceName;
    return *this;
}

UserServerBuilder& UserServerBuilder::setDatabaseServiceName(const std::string& serviceName) {
    _dbServiceName = serviceName;
    return *this;
}

std::shared_ptr<UserServer> UserServerBuilder::build() {
    //1.按管理者提供的服务名创建信道管理器，不在构建器中重复校验配置参数
    _svcChannels = std::make_shared<biterpc::SvcChannels>();
    for (const auto& name : _watchServices) {
        _svcChannels->setWatch(name);
    }

    if (!_dbServiceName.empty()) {
        _svcChannels->setWatch(_dbServiceName);
    }

    //2.各创建一份 MySQL 和 Redis 对象，数据层通过 shared_ptr 共享句柄及连接池
    auto mysql = biteodb::DBFactory::mysql(_mysqlConfig);
    auto redis = biteredis::RedisFactory::create(_redisConfig);
    auto userData = std::make_shared<UserData>(mysql, redis);
    auto sessionData = std::make_shared<SessionData>(mysql, redis);
    auto verifyCodeData = std::make_shared<VerifyCodeData>(redis);
    auto sessionManager = std::make_shared<SessionManager>(sessionData, userData);
    auto userBusiness = std::make_shared<UserBusiness>(
        sessionManager, userData, verifyCodeData, _svcChannels, _notifyServiceName, _dbServiceName);

    //3.按工厂要求用 new 创建接口，所有权随下一步调用交给 RPC 服务器
    auto* rpcService = new UserServiceImpl(userBusiness);

    //4.通过脚手架工厂创建并启动 RPC；工厂内部使用 SERVER_OWNS_SERVICE 接管接口
    auto rpcServer = biterpc::RpcServerFactory::create(_port, rpcService);
    if (!rpcServer) {
        ERR("创建用户 RPC 服务器失败: port={}", _port);
        throw std::runtime_error("创建用户 RPC 服务器失败");
    }
    // shared_ptr 的别名构造共享 rpcServer 的控制块，接口指针不单独 delete，避免重复释放。
    std::shared_ptr<UserServiceImpl> serviceImpl(rpcServer, rpcService);

    //5.创建并同步初始化服务发现，回调持有信道对象以覆盖后续节点事件处理期间
    std::shared_ptr<biterpc::SvcChannels> channels = _svcChannels;
    auto onlineCallback = [channels](std::string name, std::string serviceAddr) {
        INF("用户服务发现上线节点: service={}, address={}", name, serviceAddr);
        channels->addNode(name, serviceAddr);
    };
    auto offlineCallback = [channels](std::string name, std::string serviceAddr) {
        INF("用户服务发现下线节点: service={}, address={}", name, serviceAddr);
        channels->delNode(name, serviceAddr);
    };
    auto watcher = std::make_shared<bitesvc::SvcWatcher>(
        _etcdAddr, std::move(onlineCallback), std::move(offlineCallback));
    if (!watcher->watch()) {
        throw std::runtime_error("用户服务发现初始化失败");
    }

    //6.通过脚手架注册服务并启动续租，构建器在主程序运行期间持有 Provider
    auto provider = std::make_shared<bitesvc::SvcProvider>(_registerCenterConfig._etcdAddr,
        _registerCenterConfig._serviceName, _registerCenterConfig._serviceAddr);
    if (!provider->registry()) {
        ERR("用户服务注册失败: {}", _registerCenterConfig._serviceName);
        throw std::runtime_error("用户服务注册失败");
    }

    //7.创建只持有接口、RPC 和监控三个对象的服务器
    auto server = std::shared_ptr<UserServer>(new UserServer(serviceImpl, rpcServer, watcher));
    _serviceProvider = std::move(provider);
    INF("用户服务构建完成: port={}, service={}, address={}",
        _port, _registerCenterConfig._serviceName, _registerCenterConfig._serviceAddr);

    //8.返回已经监听并完成注册的服务器，main 调用 start 等待 Ctrl+C
    return server;
}

}  // namespace userService
