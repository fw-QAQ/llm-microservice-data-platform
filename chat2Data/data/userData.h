#pragma once

#include <memory>
#include <optional>
#include <string>

#include "common.h"

namespace userService {

class UserData {
public:
    /**
     * @brief 在类内调用脚手架工厂，创建 MySQL 和 Redis 句柄。
     * @param mysqlConfig MySQL 连接、认证和连接池配置。
     * @param redisConfig Redis 连接、认证和连接池配置。
     * @note 工厂按需建立网络连接，实际操作时报告连接或认证错误。
     */
    UserData(const MysqlConfig& mysqlConfig, const RedisConfig& redisConfig);

    /** @brief 仅向 MySQL 保存新用户。 @param user 待保存的信息。 */
    void saveUser(const UserInfo& user);

    /** @brief 仅按 ID 查询 MySQL。 @param userId 用户 ID。 @return 不存在时为空。 */
    std::optional<UserInfo> getUserById(const std::string& userId);

    /** @brief 仅按昵称查询 MySQL。 @param nickname 昵称。 @return 不存在时为空。 */
    std::optional<UserInfo> getUserByNickname(const std::string& nickname);

    /** @brief 仅按邮箱查询 MySQL。 @param email 邮箱。 @return 不存在时为空。 */
    std::optional<UserInfo> getUserByEmail(const std::string& email);

    /** @brief 仅在 MySQL 检测昵称。 @param nickname 昵称。 @return 是否找到该用户。 */
    bool isNicknameExists(const std::string& nickname);

    /** @brief 仅在 MySQL 检测邮箱。 @param email 邮箱。 @return 是否找到该用户。 */
    bool isEmailExists(const std::string& email);

    /**
     * @brief 仅写入 Redis 的三个用户 Hash，固定 1 小时过期。
     * @param user 完整用户信息。
     */
    void updateUserCache(const UserInfo& user);

    /** @brief 仅按 ID 读取 Redis。 @param userId 用户 ID。 @return 未命中时为空，不回源 MySQL。 */
    std::optional<UserInfo> getUserByIdFromCache(const std::string& userId);

    /** @brief 仅按昵称读取 Redis。 @param nickname 昵称。 @return 未命中时为空，不回源 MySQL。 */
    std::optional<UserInfo> getUserByNicknameFromCache(const std::string& nickname);

    /** @brief 仅按邮箱读取 Redis。 @param email 邮箱。 @return 未命中时为空，不回源 MySQL。 */
    std::optional<UserInfo> getUserByEmailFromCache(const std::string& email);

private:
    enum class Lookup { USER_ID, NICKNAME, EMAIL };

    /** @brief 统一执行三种 MySQL 查询。 @param value 索引值。 @param lookup 索引类型。 @return 用户或空。 */
    std::optional<UserInfo> findUser(const std::string& value, Lookup lookup);

    /** @brief 读取并校验 Redis 数据。 @param value 索引值。 @param lookup 索引类型。 @return 用户或空。 */
    std::optional<UserInfo> readUserCache(const std::string& value, Lookup lookup);

    std::shared_ptr<odb::database> _database;  // 由类内 DBFactory 创建的 ODB MySQL 句柄。
    std::shared_ptr<sw::redis::Redis> _redis;  // 由类内 RedisFactory 创建的 Redis++ 客户端。
    static constexpr int USER_CACHE_TTL_SECONDS = 60 * 60;  // 1 小时过期。
};

}  // namespace userService
