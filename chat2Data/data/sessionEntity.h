#pragma once

#include <cstdint>
#include <memory>
#include <string>

// 提供 ODB 基础声明及 odb::access，供映射类使用。
#include <odb/core.hxx>

namespace chat2Data {

// 将 SessionEntity 映射到 tbl_session；ODB 加载对象时使用 std::shared_ptr 管理其生命周期。
#pragma db object table("tbl_session") pointer(std::shared_ptr)
class SessionEntity {
public:
    /**
     * @brief 构造供 ODB 加载和业务代码赋值的空实体。
     */
    SessionEntity();

    /**
     * @brief 构造指定用户的一次登录会话。
     * @param sessionId 唯一会话 ID。
     * @param userId 会话所属用户 ID，同一用户允许关联多个会话。
     */
    SessionEntity(const std::string& sessionId, const std::string& userId);

    /** @brief 获取数据库自增主键。 @return 主键；尚未持久化时为 0。 */
    std::uint64_t getId() const noexcept;

    /** @brief 获取会话 ID。 @return 实体持有的会话 ID。 */
    const std::string& getSessionId() const noexcept;

    /** @brief 设置会话 ID。 @param sessionId 唯一会话 ID。 */
    void setSessionId(const std::string& sessionId);

    /** @brief 获取会话所属用户 ID。 @return 实体持有的用户 ID。 */
    const std::string& getUserId() const noexcept;

    /** @brief 设置会话所属用户 ID。 @param userId 允许跨会话重复的用户 ID。 */
    void setUserId(const std::string& userId);

private:
    // 允许 ODB 读写私有成员，完成对象的持久化和加载。
    friend class odb::access;

    // 将 _id 映射为列 id：无符号 BIGINT、非空、自增主键；column 显式指定无前导下划线的列名。
    #pragma db id auto column("id") type("BIGINT UNSIGNED") not_null
    std::uint64_t _id = 0;  // 数据库自增主键，由 ODB 持久化时回填。

    // 将 _sessionId 映射为列 sessionId：VARCHAR(32)、非空、唯一，用于标识一次设备登录。
    #pragma db column("sessionId") type("VARCHAR(32)") not_null unique
    std::string _sessionId;  // 唯一登录会话 ID，每个设备分别创建。

    // 将 _userId 映射为列 userId：VARCHAR(32)、非空、允许重复，支持同一用户拥有多个会话。
    #pragma db column("userId") type("VARCHAR(32)") not_null
    std::string _userId;  // 会话所属用户 ID，允许重复以支持多设备登录。
};

}  // namespace chat2Data
