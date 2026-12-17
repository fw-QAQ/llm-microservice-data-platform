#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include <odb/core.hxx>
#include <odb/nullable.hxx>

namespace aiService {

// 维护聊天会话的用户归属和恢复信息。可空字符串在业务层用空串表示，写表时转换为 NULL。
#pragma db object table("tbl_chatSession") pointer(std::shared_ptr)
class ChatSessionEntity {
public:
    /** @brief 供 ODB 加载或数据层创建会话记录。 */
    ChatSessionEntity();
    /** @brief 读取数据库自增主键。 */
    std::uint64_t getId() const;

    /** @brief 读取聊天会话 ID，与 SDK 共用。 */
    const std::string& getChatSessionId() const;
    /** @brief 设置聊天会话 ID，与 SDK 共用。 */
    void setChatSessionId(const std::string& value);

    /** @brief 读取所属用户 ID。 */
    const std::string& getUserId() const;
    /** @brief 设置所属用户 ID。 */
    void setUserId(const std::string& value);

    /** @brief 读取会话标题，首条用户消息的前 20 个字符。 */
    std::string getTitle() const;
    /** @brief 设置会话标题，首条用户消息的前 20 个字符。 */
    void setTitle(const std::string& value);

    /** @brief 读取创建时间，Unix 秒。 */
    std::int64_t getCreatedAt() const;
    /** @brief 设置创建时间，Unix 秒。 */
    void setCreatedAt(std::int64_t value);

    /** @brief 读取最近活跃时间，Unix 秒。 */
    std::int64_t getUpdatedAt() const;
    /** @brief 设置最近活跃时间，Unix 秒。 */
    void setUpdatedAt(std::int64_t value);

    /** @brief 读取用户和模型的消息总数。 */
    std::int32_t getMessageCount() const;
    /** @brief 设置用户和模型的消息总数。 */
    void setMessageCount(std::int32_t value);

    /** @brief 读取模型名称。 */
    const std::string& getModel() const;
    /** @brief 设置模型名称。 */
    void setModel(const std::string& value);

    /** @brief 读取关联的 Excel 或 SQLite 文件 ID。 */
    std::string getFileId() const;
    /** @brief 设置关联的 Excel 或 SQLite 文件 ID。 */
    void setFileId(const std::string& value);

    /** @brief 读取这个文件下的首次绑定顺序，零表示未排序。 */
    std::uint64_t getBindingOrder() const;
    /** @brief 在首次绑定 Excel 时设置序号，相同会话重试保留原值。 */
    void setBindingOrder(std::uint64_t value);

    /** @brief 读取会话类型，excel 或 database。 */
    const std::string& getSessionType() const;
    /** @brief 设置会话类型，excel 或 database。 */
    void setSessionType(const std::string& value);

    /** @brief 读取数据库重连信息，禁止写入日志。 */
    std::string getDbConnectionInfo() const;
    /** @brief 设置数据库重连信息，禁止写入日志。 */
    void setDbConnectionInfo(const std::string& value);

private:
    friend class odb::access;

    #pragma db index("chatSession_userId_i") member(_userId)
    #pragma db index("chatSession_file_order_i") member(_fileId) member(_bindingOrder)
    #pragma db id auto column("id") type("BIGINT UNSIGNED") not_null
    std::uint64_t _id = 0;  // 自增主键，更新时保留。

    #pragma db unique column("chatSessionId") type("VARCHAR(32)") not_null
    std::string _chatSessionId;  // 聊天会话 ID，与 SDK 共用。

    #pragma db column("userId") type("VARCHAR(32)") not_null
    std::string _userId;  // 所属用户 ID。

    #pragma db column("title") type("TEXT") null
    odb::nullable<std::string> _title;  // 会话标题，首条用户消息的前 20 个字符。

    #pragma db column("createdAt") type("BIGINT") not_null
    std::int64_t _createdAt = 0;  // 创建时间，Unix 秒。

    #pragma db column("updatedAt") type("BIGINT") not_null
    std::int64_t _updatedAt = 0;  // 最近活跃时间，Unix 秒。

    #pragma db column("messageCount") type("INT") not_null
    std::int32_t _messageCount = 0;  // 用户和模型的消息总数。

    #pragma db column("model") type("TEXT") not_null
    std::string _model;  // 模型名称。

    #pragma db column("fileId") type("VARCHAR(32)") null
    odb::nullable<std::string> _fileId;  // 关联的 Excel 或 SQLite 文件 ID。

    #pragma db column("bindingOrder") type("BIGINT UNSIGNED") not_null default(0)
    std::uint64_t _bindingOrder = 0;  // 仅供 MySQL 比较绑定顺序，聊天活跃时间和创建顺序都不能代替它。

    #pragma db column("sessionType") type("VARCHAR(20)") not_null
    std::string _sessionType;  // 会话类型，excel 或 database。

    #pragma db column("dbConnectionInfo") type("TEXT") null
    odb::nullable<std::string> _dbConnectionInfo;  // 数据库重连信息，禁止写入日志。

};

}  // namespace aiService
