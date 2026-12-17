#pragma once

#include <memory>

#include "aiService.pb.h"

namespace aiService {

class AIBusiness;

// 负责协议转换。框架借用参数遵循 Protobuf 固定签名，回显请求 ID，异常转换为错误码。
class AIServiceImpl : public chat2Data::AiService::AIService {
public:
    /** @brief 注入业务对象，缺少依赖时抛 AI_INVALID_ARGUMENT。 */
    explicit AIServiceImpl(std::shared_ptr<AIBusiness> business);

    /** @brief 返回 SDK 已启用的模型名称和描述。 */
    void GetModels(google::protobuf::RpcController* controller,
        const chat2Data::AiService::GetModelsRequest* request,
        chat2Data::AiService::GetModelsResponse* response, google::protobuf::Closure* done) override;

    /** @brief 创建当前用户的聊天会话，返回聊天 ID 和模型。 */
    void CreateSession(google::protobuf::RpcController* controller,
        const chat2Data::AiService::CreateChatSessionRequest* request,
        chat2Data::AiService::CreateChatSessionResponse* response, google::protobuf::Closure* done) override;

    /** @brief 列出本人聊天会话，供历史侧栏展示。 */
    void GetSessions(google::protobuf::RpcController* controller,
        const chat2Data::AiService::GetSessionsRequest* request,
        chat2Data::AiService::GetSessionsResponse* response, google::protobuf::Closure* done) override;

    /** @brief 返回本人历史消息和页面恢复所需的文件或数据库信息。 */
    void GetSessionHistory(google::protobuf::RpcController* controller,
        const chat2Data::AiService::GetSessionHistoryRequest* request,
        chat2Data::AiService::GetSessionHistoryResponse* response, google::protobuf::Closure* done) override;

    /** @brief 删除用户指定的聊天会话，文件服务删文件前也使用此接口。 */
    void DeleteSession(google::protobuf::RpcController* controller,
        const chat2Data::AiService::DeleteSessionRequest* request,
        chat2Data::AiService::DeleteSessionResponse* response, google::protobuf::Closure* done) override;

    /** @brief 将用户上传的文件关联到本人的聊天会话。 */
    void UpdateSessionFile(google::protobuf::RpcController* controller,
        const chat2Data::AiService::UpdateSessionFileRequest* request,
        chat2Data::AiService::UpdateSessionFileResponse* response, google::protobuf::Closure* done) override;

    /** @brief 通过 HTTP 建立 SSE 流，开流前异常写入协议响应，开流后由工作线程发送错误事件。 */
    void SendMessage(google::protobuf::RpcController* controller,
        const chat2Data::AiService::SendMessageRequest* request,
        chat2Data::AiService::SendMessageResponse* response, google::protobuf::Closure* done) override;

private:
    std::shared_ptr<AIBusiness> _business;  // 所有会话操作统一走业务层归属检查。
};

}  // namespace aiService
