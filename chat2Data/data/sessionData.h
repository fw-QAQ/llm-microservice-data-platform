#pragma once

#include <memory>
#include <optional>
#include <string>

#include "common.h"

namespace userService {

class SessionData {
public:
    /** @brief 在类内调用脚手架工厂初始化句柄。 @param mysqlConfig MySQL 配置。 @param redisConfig Redis 配置。 */
    SessionData(const MysqlConfig& mysqlConfig, const RedisConfig& redisConfig);

    /** @brief 仅向 MySQL 保存新会话。 @param session 会话信息。 */
    void saveSession(const SessionInfo& session);

    /** @brief 仅按 ID 查询 MySQL。 @param sessionId 会话 ID。 @return 未找到时为空。 */
    std::optional<SessionInfo> getSessionById(const std::string& sessionId);

    /** @brief 仅删除 MySQL 记录。 @param sessionId 会话 ID。 @return 数据库中是否删除了记录。 */
    bool deleteSession(const std::string& sessionId);

    /** @brief 仅写入会话 Hash，固定 3 天过期。 @param session 会话信息。 */
    void updateSessionCache(const SessionInfo& session);

    /** @brief 仅按 ID 读取 Redis。 @param sessionId 会话 ID。 @return 未命中时为空，不回源 MySQL。 */
    std::optional<SessionInfo> getSessionByIdFromCache(const std::string& sessionId);

    /** @brief 仅删除 Redis 会话键。 @param sessionId 会话 ID。 @return 缓存键是否存在并已删除。 */
    bool deleteSessionFromCache(const std::string& sessionId);

private:
    static constexpr int SESSION_CACHE_TTL_SECONDS = 3 * 24 * 60 * 60;  // 259200 秒，3 天。

    std::shared_ptr<odb::database> _database;  // 类内 DBFactory 创建的 ODB MySQL 句柄。
    std::shared_ptr<sw::redis::Redis> _redis;  // 类内 RedisFactory 创建的 Redis++ 客户端。
};

}  // namespace userService
