#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace aiService {

// MySQL 与 Redis 共享的会话元数据。登录 sessionId 不参与聊天会话的索引。
struct ChatSessionInfo {
    std::string _chatSessionId;  // 聊天会话 ID，与 SDK 共用。
    std::string _userId;  // 所属用户 ID。
    std::string _title;  // 会话标题，首条用户消息的前 20 个字符。
    std::int64_t _createdAt = 0;  // 创建时间，Unix 秒。
    std::int64_t _updatedAt = 0;  // 最近活跃时间，Unix 秒。
    std::int32_t _messageCount = 0;  // 用户和模型的消息总数。
    std::string _model;  // 模型名称。
    std::string _fileId;  // 关联的 Excel 或 SQLite 文件 ID。
    std::string _sessionType;  // 会话类型，excel 或 database。
    std::string _dbConnectionInfo;  // 数据库重连信息，禁止写入日志。
};

// 一条 SDK 消息，保留原 ID、角色和时间，供历史记录接口按原顺序展示。
struct ChatMessageInfo {
    std::string _messageId;  // SDK 消息 ID。
    std::string _chatSessionId;  // 所属聊天会话。
    std::string _role;  // user 表示用户，assistant 表示模型。
    std::string _content;  // 消息正文。
    std::int64_t _timestamp = 0;  // 发送时间，Unix 秒。
};

// 历史页同时需要恢复文件或数据库连接和聊天内容。
struct ChatSessionHistory {
    ChatSessionInfo _session;  // 当前用户的会话元数据。
    std::vector<ChatMessageInfo> _messages;  // 按发送顺序保存的历史消息。
};

}  // namespace aiService
