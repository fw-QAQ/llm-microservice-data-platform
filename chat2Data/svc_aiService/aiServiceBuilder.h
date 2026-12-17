#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include <ChatSDK.h>
#include <bite_scaffold/odb.h>
#include <bite_scaffold/redis.h>

namespace aiService {

class AIServiceServer;

// 保存 AI 服务向注册中心公布的地址和服务名。
struct RegisterCenterConfig {
    std::string _etcdAddr;  // 注册使用的 Etcd 地址，由脚手架处理配置。
    std::string _serviceName = "AiService";  // 注册服务名称。
    std::string _serviceAddr;  // 向其他服务公布的 host:port，可不同于监听地址。
};

// 启动前逐项设置配置，首次构建成功后重复 build 复用已启动的实例。
class AIServiceBuilder {
public:
    /** @brief 设置 AI 服务使用的 MySQL 连接信息，构建时交由 DBFactory 创建并检查连接。 */
    AIServiceBuilder& setMysqlConfig(const biteodb::mysql_settings& config);
    /** @brief 设置 AI 服务使用的 Redis 连接信息，构建时交由 RedisFactory 创建并检查连接。 */
    AIServiceBuilder& setRedisConfig(const biteredis::redis_settings& config);
    /** @brief 指定 SDK 独立使用的 SQLite 文件路径和启用的模型配置。 */
    AIServiceBuilder& setChatSDKConfig(const std::string& path,
        const std::vector<std::shared_ptr<ai_chat_sdk::Config>>& models);
    /** @brief 设置 AI RPC 服务接收请求的端口，默认 9006；测试可传 0 让系统分配端口。 */
    AIServiceBuilder& setPort(int port);
    /** @brief 设置 AI 服务在注册中心公布的名称和地址，供其他服务发现并调用AI RPC。 */
    AIServiceBuilder& setRegisterCenterConfig(const RegisterCenterConfig& config);
    /** @brief 设置服务发现使用的 Etcd 地址，供 AI 服务查找用户、文件、数据库和通知服务。 */
    AIServiceBuilder& setEtcdAddr(const std::string& etcdAddr);
    /** @brief 设置需要发现的服务名称列表，供 AI 业务取得这些服务的可用通信信道。 */
    AIServiceBuilder& setWatchServices(const std::vector<std::string>& serviceNames);
    /** @brief 初始化依赖并在监听后注册。配置、模型、RPC 或注册失败时抛异常并回收已建组件。 */
    std::shared_ptr<AIServiceServer> build();

private:
    biteodb::mysql_settings _mysqlConfig;  // 保存聊天会话元数据的数据库配置。
    biteredis::redis_settings _redisConfig;  // 缓存连接配置。
    int _port = 9006;  // RPC 监听端口。
    RegisterCenterConfig _registerConfig;  // 服务注册地址及名称。
    std::string _etcdAddr;  // 服务发现地址。
    std::vector<std::string> _watchServices = {
        "userService", "FileService", "DataBaseService", "NotifyService"
    };  // 关注的依赖服务名称。
    std::string _path;  // 独立的本地消息库路径。
    std::vector<std::shared_ptr<ai_chat_sdk::Config>> _models;  // 每项保存一个模型的配置。
    std::shared_ptr<AIServiceServer> _builtServer;  // 构建成功后持有服务器。
};

}  // namespace aiService
