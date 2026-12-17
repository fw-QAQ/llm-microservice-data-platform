#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../svc_aiService/common.h"

namespace odb { class database; }
namespace sw { namespace redis { class Redis; } }

namespace aiService {

// 分开提供 MySQL 和 Redis 操作。未找到返回空值，存储故障抛 Chat2DataException。
class ChatSessionData {
public:
    /** @brief 注入共享连接池，缺少依赖时抛 AI_INVALID_ARGUMENT。 */
    ChatSessionData(std::shared_ptr<odb::database> database, std::shared_ptr<sw::redis::Redis> redis);

    /** @brief 按聊天 ID 插入或更新元数据，禁止覆盖其他用户的记录或替换已绑定文件。 */
    void saveChatSession(const ChatSessionInfo& info);
    /** @brief 查单个聊天 ID，未找到返回 nullopt。 */
    std::optional<ChatSessionInfo> getChatSessionById(const std::string& id);
    /** @brief 按最近活跃时间倒序查询所属会话，没有会话时返回空列表。 */
    std::vector<ChatSessionInfo> getChatSessionsByUserId(const std::string& userId);
    /** @brief 锁定文件后只更新会话的文件 ID 和首次绑定顺序，文件未上传、类型或归属不符时抛异常。 */
    void updateSessionFile(const ChatSessionInfo& info, const std::string& fileId);
    /** @brief 删除已验证的会话并清空仍指向它的 Excel 关联，记录已消失返回 false。 */
    bool deleteChatSessionById(const ChatSessionInfo& info);

    /** @brief 替换整个会话 Hash 并设置三天有效期，编码或写入失败抛异常。 */
    void updateChatSessionCache(const ChatSessionInfo& info);
    /** @brief 读取单个 Hash，未命中返回 nullopt，Redis 和 JSON 故障分别抛异常。 */
    std::optional<ChatSessionInfo> getChatSessionFromCache(const std::string& id);
    /** @brief 删除指定聊天会话的缓存，键已不存在时正常返回。 */
    void deleteChatSessionCache(const std::string& id);

private:
    std::shared_ptr<odb::database> _database;  // 会话与文件表共用 MySQL 事务。
    std::shared_ptr<sw::redis::Redis> _redis;  // 元数据 Hash 的 Redis 连接池。
};

}  // namespace aiService
