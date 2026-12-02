#include <stdexcept>

#include "redis.h"

namespace biteredis {

std::shared_ptr<sw::redis::Redis> RedisFactory::create(const redis_settings& settings) {
    if (settings.host.empty()) {
        throw std::invalid_argument("Redis host must not be empty");
    }
    if (settings.port <= 0 || settings.port > 65535) {
        throw std::invalid_argument("Redis port must be between 1 and 65535");
    }
    if (settings.db < 0) {
        throw std::invalid_argument("Redis database index must not be negative");
    }
    if (settings.connection_pool_size == 0) {
        throw std::invalid_argument("Redis connection pool size must be greater than zero");
    }

    // 使用成员赋值保持 C++17 兼容；Redis++ 按这些配置完成连接、认证和数据库选择。
    sw::redis::ConnectionOptions connectionOptions;
    connectionOptions.host = settings.host;
    connectionOptions.port = settings.port;
    connectionOptions.user = settings.user;
    connectionOptions.password = settings.passwd;
    connectionOptions.db = settings.db;

    // Redis++ 内部管理连接的借出和归还，调用方可以共享同一个客户端。
    sw::redis::ConnectionPoolOptions poolOptions;
    poolOptions.size = settings.connection_pool_size;

    return std::make_shared<sw::redis::Redis>(connectionOptions, poolOptions);
}

}  // namespace biteredis
