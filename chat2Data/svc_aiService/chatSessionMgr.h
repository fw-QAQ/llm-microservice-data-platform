#pragma once

#include <array>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "common.h"

namespace fileService { class FileData; }

namespace aiService {

class ChatSessionData;

// 协调单个会话的回填与失效。MySQL 负责归属及关联，Redis 只保存最近读取的记录。
class ChatSessionMgr {
public:
    /** @brief 注入会话及文件数据对象，文件数据对象负责清除 Excel 文件详情缓存。 */
    ChatSessionMgr(std::shared_ptr<ChatSessionData> data, std::shared_ptr<fileService::FileData> files);
    /** @brief 比较已读取的归属，不再次查询。 */
    bool isSessionOwner(const ChatSessionInfo& info, const std::string& userId) const;
    /**
     * @brief 保存聊天会话并删除旧缓存，标题按 UTF-8 字符截取前 20 字。
     * @param info 新会话标题为空，已有消息时传首条用户消息或已截取的标题。
     * @throws chat2Data::Chat2DataException 标题编码错误或存储失败，缓存删除失败时 MySQL 已提交。
     */
    void saveChatSession(const ChatSessionInfo& info);
    /** @brief 查询完整的用户列表，直接读取 MySQL，空列表表示尚未建会话。 */
    std::vector<ChatSessionInfo> getChatSessionsByUserId(const std::string& userId);
    /** @brief 先读缓存，未命中时查询 MySQL 并回填。查无记录返回 nullopt，后端失败抛异常。 */
    std::optional<ChatSessionInfo> getChatSessionById(const std::string& id);
    /** @brief 删除归属已核对的会话，未找到抛异常，提交后尝试删除所有相关缓存。 */
    void deleteChatSession(const ChatSessionInfo& info);
    /** @brief 为当前会话保存业务文件 ID，并删除会话缓存，关联冲突抛项目异常。 */
    void updateSessionFile(const ChatSessionInfo& info, const std::string& fileId);

private:
    /** @brief 提交会话删除后分别清理缓存，任意一项失败都报告 Redis 故障。 */
    void invalidateCaches(const ChatSessionInfo& info);
    std::shared_ptr<ChatSessionData> _data;  // 会话元数据和缓存。
    std::shared_ptr<fileService::FileData> _files;  // 复用文件服务的缓存键和删除接口。
    static constexpr std::size_t LOCK_COUNT = 64;  // 分组加锁，限制常驻锁数量。
    std::array<std::mutex, LOCK_COUNT> _locks;  // 同一 ID 共用一把锁，避免旧查询在删除后回填缓存。
};

}  // namespace aiService
