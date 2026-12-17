#pragma once

#include "common.h"
#include "LLMManager.h"
#include "SessionManager.h"

#include <string>
#include <memory>
#include <vector>
#include <unordered_map>
#include <functional>
#include <map>

namespace ai_chat_sdk {

class ChatSDK {
public:

    // 初始化 SDK，同时指定数据库路径
    explicit ChatSDK(
        const std::string& dbName = "chatDB.db",
        SessionIdFormat format = SessionIdFormat::DEFAULT
    );

    // ========== 模型管理 ==========

    bool initModels(
        const std::vector<std::shared_ptr<Config>>& configs
    );

    std::vector<ModelInfo> getAvailableModels();

    // ========== 会话管理 ==========

    std::string createSession(
        const std::string& modelName
    );

    std::shared_ptr<Session> getSession(
        const std::string& sessionId
    );

    std::vector<std::string> getSessionList();

    bool deleteSession(
        const std::string& sessionId
    );

    // ========== 聊天接口 ==========

    // 普通响应
    std::string sendMessage(
        const std::string& sessionId,
        const std::string& message
    );

    // 流式响应，默认保存用户输入和完整模型回复。
    void sendMessageStream(
        const std::string& sessionId,
        const std::string& message,
        std::function<void(const std::string&, bool)> callback
    );

    /**
     * @brief 使用会话历史和本次输入调用模型，按增量回调，成功时最后回调一次空串和 true。
     * @param sessionId 已创建的会话 ID。
     * @param message 本轮用户输入或内部提示词。
     * @param callback 接收增量和完成标记。模型或存储失败时不发完成标记。
     * @param saveHistory true 自动保存输入和回复，false 仅在本次请求中使用输入和回复。
     */
    void sendMessageStream(
        const std::string& sessionId,
        const std::string& message,
        std::function<void(const std::string&, bool)> callback,
        bool saveHistory
    );

    /** @brief 按指定角色和正文保存一条业务消息，由会话管理器分配 ID。会话不存在或写入失败返回 false。 */
    bool addMessage(const std::string& sessionId, const Message& message);

private:

    // ========== Provider 管理 ==========

    void registerAllProvider(
        const std::vector<std::shared_ptr<Config>>& configs
    );

    void initProviders(
        const std::vector<std::shared_ptr<Config>>& configs
    );

    bool apiProviderInit(
        const std::string& modelName,
        const std::shared_ptr<ApiConfig>& apiConfig
    );

    bool ollamaProviderInit(
        const std::string& modelName,
        const std::shared_ptr<OllamaConfig>& ollamaConfig
    );

private:

    // SDK 是否完成初始化
    bool _initialized = false;

    // 模型配置
    std::unordered_map<
        std::string,
        std::shared_ptr<Config>
    > _configs;

    // 模型管理
    LLMManager _llmManager;

    // 会话管理
    SessionManager _sessionManager;
};

} // namespace ai_chat_sdk
