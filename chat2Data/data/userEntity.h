#pragma once

#include <cstdint>
#include <memory>
#include <string>

// 提供 ODB 基础声明及 odb::access，供映射类使用。
#include <odb/core.hxx>

#include "../svc_userService/common.h"

namespace chat2Data {

// 将 UserEntity 映射到 tbl_user；ODB 加载对象时使用 std::shared_ptr 管理其生命周期。
#pragma db object table("tbl_user") pointer(std::shared_ptr)
class UserEntity {
public:
    /**
     * @brief 构造供 ODB 加载和业务代码赋值的空实体。
     */
    UserEntity();

    /**
     * @brief 构造初始未登录的用户实体。
     * @param userId 唯一业务用户 ID。
     * @param nickname 唯一昵称。
     * @param email 唯一邮箱。
     * @param encryptedPassword 由业务层处理后的密码结果，禁止传入明文。
     */
    UserEntity(const std::string& userId, const std::string& nickname,
               const std::string& email, const std::string& encryptedPassword);

    /** @brief 获取数据库自增主键。 @return 主键；尚未持久化时为 0。 */
    std::uint64_t getId() const noexcept;

    /** @brief 获取业务用户 ID。 @return 实体持有的用户 ID。 */
    const std::string& getUserId() const noexcept;

    /** @brief 设置业务用户 ID。 @param userId 唯一用户 ID。 */
    void setUserId(const std::string& userId);

    /** @brief 获取昵称。 @return 实体持有的昵称。 */
    const std::string& getNickname() const noexcept;

    /** @brief 设置昵称。 @param nickname 唯一昵称。 */
    void setNickname(const std::string& nickname);

    /** @brief 获取邮箱。 @return 实体持有的邮箱。 */
    const std::string& getEmail() const noexcept;

    /** @brief 设置邮箱。 @param email 唯一邮箱。 */
    void setEmail(const std::string& email);

    /** @brief 获取已处理的密码。 @return 实体持有的密码存储结果。 */
    const std::string& getPassword() const noexcept;

    /** @brief 设置已处理的密码。 @param encryptedPassword 业务层处理后的密码，禁止明文。 */
    void setPassword(const std::string& encryptedPassword);

    /** @brief 获取账号在线状态。 @return ONLINE 或 OFFLINE。 */
    UserStatus getStatus() const noexcept;

    /** @brief 设置账号在线状态。 @param status ONLINE 或 OFFLINE。 */
    void setStatus(UserStatus status) noexcept;

private:
    // 允许 ODB 读写私有成员，完成对象的持久化和加载。
    friend class odb::access;

    // 将 _id 映射为列 id：无符号 BIGINT、非空、自增主键；column 显式指定无前导下划线的列名。
    #pragma db id auto column("id") type("BIGINT UNSIGNED") not_null
    std::uint64_t _id = 0;  // 数据库自增主键，由 ODB 持久化时回填。

    // 将 _userId 映射为列 userId：VARCHAR(32)、非空、唯一，供用户标识和关联查询使用。
    #pragma db column("userId") type("VARCHAR(32)") not_null unique
    std::string _userId;  // 唯一业务用户 ID，与会话表中的 userId 对应。

    // 将 _nickname 映射为列 nickname：VARCHAR(32)、非空、唯一，支持昵称登录。
    #pragma db column("nickname") type("VARCHAR(32)") not_null unique
    std::string _nickname;  // 唯一用户昵称，支持昵称密码登录。

    // 将 _email 映射为列 email：VARCHAR(255)、非空、唯一，支持邮箱登录。
    #pragma db column("email") type("VARCHAR(255)") not_null unique
    std::string _email;  // 唯一用户邮箱，支持邮箱登录和验证码发送。

    // 将 _password 映射为列 password：TEXT、非空；成员仅接收业务层处理后的密码结果。
    #pragma db column("password") type("TEXT") not_null
    std::string _password;  // 仅保存业务层处理后的密码结果，不负责加密或登录校验。

    // 将 _status 映射为列 status：TINYINT、非空；保存 UserStatus 枚举对应的数值。
    #pragma db column("status") type("TINYINT") not_null
    UserStatus _status = UserStatus::OFFLINE;  // 账号在线状态，默认离线。
};

}  // namespace chat2Data
