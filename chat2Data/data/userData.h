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

// MySQL 和 Redis 方法各自独立；缓存命中、数据库回源、写后删除等策略由业务层负责组合。
class UserData {
public:
    /**
     * @brief 保存构建器统一创建的 MySQL 和 Redis 共享句柄。
     * @param database 非空 ODB 数据库对象，与会话数据层共享同一连接池。
     * @param redis 非空 Redis 客户端，与会话、验证码数据层共享同一连接池。
     * @throws chat2Data::Chat2DataException 任一句柄为空时报 USER_INVALID_ARGUMENT。
     * @note 本类不创建连接句柄，实际操作时按原有错误码报告连接或认证错误。
     */
    UserData(std::shared_ptr<odb::database> database, std::shared_ptr<sw::redis::Redis> redis);

    /**
     * @brief 按业务用户 ID 向 MySQL 保存用户，已存在则更新，不存在则插入。
     * @param userInfo 完整用户信息，密码必须是业务层处理后的结果。
     * @param syncSessionStatus 默认为 false，保存传入的全部业务字段；为 true 时只同步已有用户在线状态，
     *                          在用户行锁内按数据库会话计算状态，保留数据库中当前的其他字段。
     * @throws chat2Data::Chat2DataException 昵称/邮箱冲突、状态同步时用户不存在或 MySQL 操作失败。
     * @note 正常返回表示事务已提交；更新保留数据库自增主键。不访问 Redis，也不负责计算密码哈希。
     *       调用方负责在更新后删除旧缓存，昵称或邮箱变化时也需删除原索引缓存。
     */
    void saveUser(const UserInfo& userInfo, bool syncSessionStatus = false);

    /**
     * @brief 按用户 ID 查询 MySQL。
     * @param userId 非空业务用户 ID。
     * @return 用户信息；查询未找到时返回 std::nullopt。
     * @throws chat2Data::Chat2DataException MySQL 查询失败。
     */
    std::optional<UserInfo> getUserById(const std::string& userId);

    /**
     * @brief 按昵称查询 MySQL。
     * @param nickname 非空用户昵称。
     * @return 用户信息；查询未找到时返回 std::nullopt。
     * @throws chat2Data::Chat2DataException MySQL 查询失败。
     */
    std::optional<UserInfo> getUserByNickname(const std::string& nickname);

    /**
     * @brief 按邮箱查询 MySQL。
     * @param email 非空用户邮箱。
     * @return 用户信息；查询未找到时返回 std::nullopt。
     * @throws chat2Data::Chat2DataException MySQL 查询失败。
     */
    std::optional<UserInfo> getUserByEmail(const std::string& email);

    /** @brief 仅在 MySQL 检测昵称。 @param nickname 昵称。 @return 是否找到该用户。 */
    bool isNicknameExists(const std::string& nickname);

    /** @brief 仅在 MySQL 检测邮箱。 @param email 邮箱。 @return 是否找到该用户。 */
    bool isEmailExists(const std::string& email);

    /**
     * @brief 仅写入 Redis 的三个用户 Hash，固定 1 小时过期。
     * @param userInfo 完整用户信息，status 仅允许 ONLINE/OFFLINE。
     * @note 三个键分别为 user:ID、user:nickname:昵称、user:email:邮箱，每个 Hash 均保存完整记录。
     *       字段值独立编码为 JSON；这是显式回填操作，普通缓存读取不会续期。
     */
    void updateUserCache(const UserInfo& userInfo);

    /**
     * @brief 按用户 ID读取 Redis Hash，不回源 MySQL。
     * @param userId 非空用户 ID。
     * @return 用户信息；缓存未命中时返回空值。
     * @throws chat2Data::Chat2DataException JSON 解析失败或 Redis 操作失败。
     */
    std::optional<UserInfo> getUserByIdFromCache(const std::string& userId);

    /**
     * @brief 按用户昵称读取 Redis Hash，不回源 MySQL。
     * @param nickname 非空用户昵称。
     * @return 用户信息；缓存未命中时返回空值。
     * @throws chat2Data::Chat2DataException JSON 解析失败或 Redis 操作失败。
     */
    std::optional<UserInfo> getUserByNicknameFromCache(const std::string& nickname);

    /**
     * @brief 按用户邮箱读取 Redis Hash，不回源 MySQL。
     * @param email 非空用户邮箱。
     * @return 用户信息；缓存未命中时返回空值。
     * @throws chat2Data::Chat2DataException JSON 解析失败或 Redis 操作失败。
     */
    std::optional<UserInfo> getUserByEmailFromCache(const std::string& email);

    /**
     * @brief 同时删除 ID、昵称、邮箱三个 Redis 缓存入口，缓存已不存在也可正常返回。
     * @param userInfo 提供用户 ID、昵称和邮箱的用户记录，用于定位三个旧缓存键。
     * @throws chat2Data::Chat2DataException Redis 命令失败。
     */
    void deleteUserCache(const UserInfo& userInfo);

private:
    std::shared_ptr<odb::database> _database;  // 构建器注入的共享 ODB MySQL 对象及连接池。
    std::shared_ptr<sw::redis::Redis> _redis;  // 构建器注入的共享 Redis++ 客户端及连接池。
    static constexpr int USER_CACHE_TTL_SECONDS = 60 * 60;  // 1 小时过期。
};

}  // namespace userService
