#pragma once

#include <array>
#include <atomic>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <ChatSDK.h>
#include <brpc/progressive_attachment.h>

#include "common.h"

namespace chat2Data { namespace AiService { class SendMessageRequest; } }
namespace biterpc { class SvcChannels; }

namespace aiService {

class ChatSessionMgr;

// 按用户隔离 ChatSDK 会话。userId 来自已鉴权的网关或文件服务，业务失败抛 Chat2DataException。
class AIBusiness {
public:
    /** @brief 注入已初始化的 SDK、会话管理器和服务发现信道，依赖缺失抛异常。 */
    AIBusiness(std::shared_ptr<ai_chat_sdk::ChatSDK> sdk, std::shared_ptr<ChatSessionMgr> sessions,
               std::shared_ptr<biterpc::SvcChannels> channels);
    /** @brief 获取 SDK 初始化成功的模型，RPC 只返回名称和描述。 */
    std::vector<ai_chat_sdk::ModelInfo> getModels() const;
    /** @brief 创建 excel 或 database 会话。数据库连接 JSON 可包含密码，禁止写入日志。 */
    ChatSessionInfo createSession(const std::string& userId, const std::string& model,
                                  const std::string& type, const std::string& connection);
    /** @brief 获取当前用户按活跃时间倒序排列的会话，未创建时返回空列表。 */
    std::vector<ChatSessionInfo> getSessions(const std::string& userId);
    /** @brief 获取本人会话，ID 无效、未找到和越权分别抛出对应异常。 */
    ChatSessionInfo getChatSessionById(const std::string& userId, const std::string& id);
    /** @brief 获取本人会话的文件或连接信息与 SDK 消息，SDK 读取失败不返回空历史。 */
    ChatSessionHistory getSessionHistory(const std::string& userId, const std::string& id);
    /** @brief 删除本人的会话及 SDK 消息，不删除用户文件或断开数据库连接。 */
    void deleteSession(const std::string& userId, const std::string& id);
    /** @brief 绑定本人的 Excel 或 SQLite 文件，禁止替换数据来源。 */
    void updateSessionFile(const std::string& userId, const std::string& id, const std::string& fileId);

    using Stream = butil::intrusive_ptr<brpc::ProgressiveAttachment>;
    /**
     * @brief 核对会话和数据来源，再启动独立线程，主调方返回后继续输出 SSE。
     * @param request 按网关鉴权结果填写的请求，工作线程持有副本。
     * @param openStream 仅在当前 RPC 线程同步调用，返回由 brpc 管理生命周期的响应流。
     * @throws chat2Data::Chat2DataException 开流前的参数、归属、会话占用或连接错误。
     */
    void sendMessage(const chat2Data::AiService::SendMessageRequest& request,
                     const std::function<Stream()>& openStream);

private:
    /** @brief 保护一次会话操作的准备阶段。若同一会话仍在推送，抛 AI_SESSION_BUSY。 */
    std::unique_lock<std::mutex> lockSession(const std::string& id);

    std::shared_ptr<ai_chat_sdk::ChatSDK> _chatSDK;  // 管理模型、SQLite 会话及消息。
    std::shared_ptr<ChatSessionMgr> _sessions;  // 管理用户归属和会话元数据。
    std::shared_ptr<biterpc::SvcChannels> _channels;  // 持有服务发现维护的依赖信道。
    static constexpr std::size_t LOCK_COUNT = 64;  // 与会话管理器一样，按 ID 分组，限制常驻锁数量。
    std::array<std::mutex, LOCK_COUNT> _sessionLocks;  // 保护检查会话到登记工作线程之间的间隔。
    std::mutex _workerMutex;  // 只保护任务表，不在持锁期间等待模型回复。
    // 业务写入结束后即可读取历史。此时线程可能仍在发送最后一个 SSE 事件。
    struct SendTask {
        std::atomic<bool> _finished{false};  // true 表示线程已停止访问会话，false 表示会话仍被占用。
        std::future<void> _thread;  // 析构时等待异步线程退出，先于完成标记和 SDK 释放。
    };
    std::map<std::string, SendTask> _workers;  // 聊天 ID 对应的工作线程，map 插入不会改变已有节点地址。
};

}  // namespace aiService
