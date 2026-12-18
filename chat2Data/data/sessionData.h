#pragma once

#include <memory>
#include <optional>
#include <string>

#include "common.h"

namespace odb { class database; }
namespace sw {
namespace redis { class Redis; }
}

namespace userService {

// 业务字段由 UserBusiness 入口校验；数据接口接收已校验参数，按本项目统一写入的缓存格式读写。

// 本类分别提供 MySQL 会话记录与 Redis 缓存操作，不自动执行旁路缓存回源或状态更新。
class SessionData {
public:
    /**
     * @brief 保存构建器统一创建的 MySQL 和 Redis 共享句柄。
     * @param database 非空 ODB 对象，与用户数据层共享连接池。
     * @param redis 非空 Redis 客户端，与用户、验证码数据层共享连接池。
     * @throws chat2Data::Chat2DataException 任一句柄为空时报 USER_INVALID_ARGUMENT。
     */
    SessionData(std::shared_ptr<odb::database> database, std::shared_ptr<sw::redis::Redis> redis);

    /**
     * @brief 仅向 MySQL 插入新会话，正常返回表示事务提交成功。
     * @param sessionInfo 会话 ID 和所属用户 ID；同一用户允许关联多个不同会话。
     * @throws chat2Data::Chat2DataException 会话 ID 冲突或 MySQL 操作失败。
     * @note 失败通过异常表达，故无需再返回 bool；本方法不访问 Redis，也不更新用户在线状态。
     */
    void saveSession(const SessionInfo& sessionInfo);

    /**
     * @brief 按会话 ID 查询 MySQL。
     * @param sessionId 非空会话 ID。
     * @return 会话信息；未找到时返回空值。
     * @throws chat2Data::Chat2DataException MySQL 操作失败。
     */
    std::optional<SessionInfo> getSessionById(const std::string& sessionId);

    /**
     * @brief 仅删除 MySQL 中指定会话的记录。
     * @param sessionId 会话 ID。
     * @return 确实删除记录为 true，记录已不存在为 false；false 不表示数据库操作失败。
     * @throws chat2Data::Chat2DataException MySQL 操作失败。
     */
    bool deleteSession(const std::string& sessionId);

    /**
     * @brief 替换会话 Hash 并固定设置三天缓存 TTL。
     * @param sessionInfo 会话 ID 和用户 ID，作为两个 JSON 编码的 Hash 字段。
     * @note 键为 session:会话ID；三天仅控制 Redis 缓存，不是 MySQL 会话的绝对有效期。
     */
    void updateSessionCache(const SessionInfo& sessionInfo);

    /**
     * @brief 按会话 ID 读取 Redis Hash，不回源 MySQL。
     * @param sessionId 非空会话 ID。
     * @return 会话信息；缓存未命中时返回空值。
     * @throws chat2Data::Chat2DataException JSON 解析失败或 Redis 操作失败。
     */
    std::optional<SessionInfo> getSessionByIdFromCache(const std::string& sessionId);

    /** @brief 仅删除 Redis 会话键。 @param sessionId 会话 ID。 @return 缓存键是否存在并已删除。 */
    bool deleteSessionFromCache(const std::string& sessionId);

private:
    static constexpr int SESSION_CACHE_TTL_SECONDS = 3 * 24 * 60 * 60;  // 259200 秒，3 天。

    std::shared_ptr<odb::database> _database;  // 构建器注入的共享 ODB MySQL 对象及连接池。
    std::shared_ptr<sw::redis::Redis> _redis;  // 构建器注入的共享 Redis++ 客户端及连接池。
};

}  // namespace userService
