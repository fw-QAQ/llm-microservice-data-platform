#pragma once

#include <memory>
#include <string>
#include <vector>

#include <bite_scaffold/odb.h>
#include <bite_scaffold/redis.h>

#include "common.h"
#include "userServer.h"

namespace bitesvc { class SvcProvider; }
namespace biterpc { class SvcChannels; }

namespace userService {

/** @brief 管理者提供的服务注册配置，构建器原样传给脚手架。 */
struct RegisterCenterConfig {
    std::string _etcdAddr;  // 服务注册使用的 Etcd 地址。
    std::string _serviceName;  // 注册键 /服务名/实例ID 中的服务名。
    std::string _serviceAddr;  // 向调用方公布的 host:port 地址。
};

/** @brief 分别保存各项配置并组装用户服务器；配置与 build 不支持并发调用。 */
class UserServerBuilder {
public:
    /** @brief 初始化未配置状态；build 前必须设置全部配置。 */
    UserServerBuilder();

    /**
     * @brief 保存 MySQL 配置，由 build 调用脚手架 MySQL 工厂完成参数检查。
     * @param mysqlConfig 复用脚手架的 MySQL 配置，端口范围 1~65535。
     * @return 当前构建器。
     */
    UserServerBuilder& setMysqlConfig(const MysqlConfig& mysqlConfig);

    /**
     * @brief 保存 Redis 配置，由 build 调用脚手架 Redis 工厂完成参数检查。
     * @param redisConfig 复用脚手架配置，支持空密码及 ACL 用户。
     * @return 当前构建器。
     */
    UserServerBuilder& setRedisConfig(const RedisConfig& redisConfig);

    /** @brief 保存管理者配置的 RPC 端口，直接交给脚手架启动监听。 @return 当前构建器。 */
    UserServerBuilder& setPort(int port);

    /**
     * @brief 设置注册中心、服务名和对外地址；对外端口允许与监听端口存在映射。
     * @param registerConfig 管理者配置的注册中心地址、服务名和对外地址，构建器不校验其内容。
     * @return 当前构建器。
     */
    UserServerBuilder& setRegisterCenterConfig(const RegisterCenterConfig& registerConfig);

    /** @brief 保存管理者配置的服务发现地址，直接交给服务监控对象。 @return 当前构建器。 */
    UserServerBuilder& setEtcdAddr(const std::string& etcdAddr);

    /**
     * @brief 设置需要维护 RPC 信道的服务名列表。
     * @param serviceNames 管理者配置的监控服务名列表，构建器按原值设置监控。
     * @return 当前构建器。
     */
    UserServerBuilder& setWatchServices(const std::vector<std::string>& serviceNames);

    /** @brief 保存调用验证码邮件 RPC 时使用的通知服务名，须同时加入监控列表。 @return 当前构建器。 */
    UserServerBuilder& setNotifyServiceName(const std::string& serviceName);

    /** @brief 设置退出登录清理数据库连接所调用的服务名，并将其加入监控列表。 */
    UserServerBuilder& setDatabaseServiceName(const std::string& serviceName);

    /**
     * @brief 依次创建信道管理、数据层、会话管理、业务及 RPC 接口，完成监听、发现和注册。
     * @return 已开始监听并完成发现、注册的服务器，调用 start 等待控制台退出。
     * @details 每个服务实例使用独立构建器，注册续租由构建器持有，须存活到服务退出。
     *          Etcd 须在启动前就绪，初始化直接在主线程执行。
     *          回调持有信道管理器，不捕获 Builder。MySQL/Redis 连接沿用按需建立语义。
     * @throws std::exception 脚手架工厂、组件构造或启动失败；调用前须已初始化 bitelog。
     */
    std::shared_ptr<UserServer> build();

private:
    MysqlConfig _mysqlConfig;  // MySQL 主机、端口、认证、库名、字符集和池容量。
    RedisConfig _redisConfig;  // Redis 主机、端口、ACL、库索引和池容量。
    int _port;  // RPC 监听端口，初始为 0，使用时直接交给脚手架。
    RegisterCenterConfig _registerCenterConfig;  // 服务注册配置。
    std::string _etcdAddr;  // 服务发现使用的 Etcd 地址。
    std::vector<std::string> _watchServices;  // 允许维护信道的服务名称集合。
    std::string _dbServiceName;  // 退出登录清理连接的数据库服务。
    std::string _notifyServiceName = "NotifyService";  // 发送验证码时选择的通知服务名称。
    std::shared_ptr<bitesvc::SvcProvider> _serviceProvider;  // 持有注册续租，构建器析构后停止续租。
    std::shared_ptr<biterpc::SvcChannels> _svcChannels;  // 按监控服务名称维护 RPC 节点信道。
};

}  // namespace userService
