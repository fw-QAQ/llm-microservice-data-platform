#pragma once

#include <cstddef>
#include <memory>
#include <string>

#include <sw/redis++/redis.h>

namespace biteredis {

struct redis_settings {
    int db = 0;  // Redis 数据库索引，默认使用 0 号库。
    int port = 6379;  // Redis TCP 端口，有效范围为 1～65535。
    std::string host;  // Redis 主机地址，创建客户端前必须填写。
    std::string user = "default";  // Redis ACL 用户名，默认使用 default 用户。
    std::string passwd;  // Redis 认证密码，无密码实例可留空。
    std::size_t connection_pool_size = 3;  // 客户端连接池容量，必须大于 0。
};

class RedisFactory {
public:
    /**
     * @brief 按连接配置创建由连接池支持的 Redis++ 客户端。
     * @param settings Redis 主机、端口、认证信息、数据库索引及连接池容量。
     * @return 共享管理的 Redis++ 客户端，可直接调用 Hash、事务等原生接口。
     * @throws std::invalid_argument 主机为空、端口越界、数据库索引为负或连接池容量为 0。
     * @note Redis++ 在执行命令时按需建立连接；创建成功不代表网络连接或认证已验证。
     */
    static std::shared_ptr<sw::redis::Redis> create(const redis_settings& settings);
};

}  // namespace biteredis
