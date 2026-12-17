#include <utility>

#include <bite_scaffold/log.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>

#include "aiBusiness.h"
#include "aiServiceImpl.h"
#include "errorHandler.h"

namespace aiService {
namespace {

namespace rpc = chat2Data::AiService;
using chat2Data::ErrorCode;

/** @brief 清除部分填充的结果，仅回传请求 ID、错误码和固定描述，防止泄露数据库连接信息。 */
template <typename Response>
void setError(Response* response, ErrorCode code) {
    const std::string id = response->request_id();
    response->Clear();
    response->set_request_id(id);
    response->set_error_code(static_cast<int>(code));
    response->set_error_msg(chat2Data::error2String(code));
    WRN("AI 请求失败: method={}, requestId={}, code={}", Response::descriptor()->name(), id, static_cast<int>(code));
}

}  // namespace

AIServiceImpl::AIServiceImpl(std::shared_ptr<AIBusiness> business) : _business(std::move(business)) {
    if (!_business) {
        throw chat2Data::Chat2DataException(ErrorCode::AI_INVALID_ARGUMENT);
    }
}

void AIServiceImpl::GetModels(google::protobuf::RpcController*,
        const rpc::GetModelsRequest* request,
        rpc::GetModelsResponse* response, google::protobuf::Closure* done) {
    //1.保证所有返回路径只完成一次回调，复用响应对象时清理上次结果。
    brpc::ClosureGuard guard(done);
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.返回 SDK 已启用的模型名称和描述。
        rpc::GetModelsResult& result = *response->mutable_result();
        for (const ai_chat_sdk::ModelInfo& model : _business->getModels()) {
            rpc::ModelInfo& item = *result.add_models();
            item.set_name(model._name);
            item.set_desc(model._desc);
        }
        response->set_error_code(static_cast<int>(ErrorCode::SUCCESS));
        INF("AI 请求完成: method=GetModels, requestId={}", request->request_id());
    } catch (const chat2Data::Chat2DataException& error) {
        setError(response, error.getErrorCode());
    } catch (...) {
        setError(response, ErrorCode::AI_BUSINESS_ERROR);
    }
}

void AIServiceImpl::CreateSession(google::protobuf::RpcController*,
        const rpc::CreateChatSessionRequest* request,
        rpc::CreateChatSessionResponse* response, google::protobuf::Closure* done) {
    //1.保证所有返回路径只完成一次回调，复用响应对象时清理上次结果。
    brpc::ClosureGuard guard(done);
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.创建当前用户的聊天会话，返回聊天 ID 和模型。
        const ChatSessionInfo info = _business->createSession(request->user_id(), request->model(),
            request->session_type(), request->db_connection_info());
        rpc::CreateChatSessionData& session = *response->mutable_result()->mutable_session();
        session.set_chat_session_id(info._chatSessionId);
        session.set_model(info._model);
        response->set_error_code(static_cast<int>(ErrorCode::SUCCESS));
        INF("AI 请求完成: method=CreateSession, requestId={}", request->request_id());
    } catch (const chat2Data::Chat2DataException& error) {
        setError(response, error.getErrorCode());
    } catch (...) {
        setError(response, ErrorCode::AI_BUSINESS_ERROR);
    }
}

void AIServiceImpl::GetSessions(google::protobuf::RpcController*,
        const rpc::GetSessionsRequest* request,
        rpc::GetSessionsResponse* response, google::protobuf::Closure* done) {
    //1.保证所有返回路径只完成一次回调，复用响应对象时清理上次结果。
    brpc::ClosureGuard guard(done);
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.列出本人聊天会话，供历史侧栏展示。
        rpc::GetSessionsResult& result = *response->mutable_result();
        for (const ChatSessionInfo& info : _business->getSessions(request->user_id())) {
            rpc::SessionInfo& item = *result.add_sessioninfo();
            item.set_id(info._chatSessionId);
            item.set_model(info._model);
            item.set_title(info._title);
            item.set_created_at(info._createdAt);
            item.set_updated_at(info._updatedAt);
            item.set_message_count(info._messageCount);
            // 当前标题约定为第一条用户消息的前 20 个字符，空会话尚无标题。
            item.set_first_user_message_content(info._title);
            item.set_session_type(info._sessionType);
            item.set_db_connection_info(info._dbConnectionInfo);
        }
        response->set_error_code(static_cast<int>(ErrorCode::SUCCESS));
        INF("AI 请求完成: method=GetSessions, requestId={}", request->request_id());
    } catch (const chat2Data::Chat2DataException& error) {
        setError(response, error.getErrorCode());
    } catch (...) {
        setError(response, ErrorCode::AI_BUSINESS_ERROR);
    }
}

void AIServiceImpl::GetSessionHistory(google::protobuf::RpcController*,
        const rpc::GetSessionHistoryRequest* request,
        rpc::GetSessionHistoryResponse* response, google::protobuf::Closure* done) {
    //1.保证所有返回路径只完成一次回调，复用响应对象时清理上次结果。
    brpc::ClosureGuard guard(done);
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.返回本人历史消息和页面恢复所需的文件或数据库信息。
        const ChatSessionHistory history = _business->getSessionHistory(request->user_id(),
            request->chat_session_id());
        rpc::GetSessionHistoryResult& result = *response->mutable_result();
        result.set_file_id(history._session._fileId);
        result.set_session_type(history._session._sessionType);
        result.set_db_connection_info(history._session._dbConnectionInfo);
        for (const ChatMessageInfo& message : history._messages) {
            rpc::HistoryMessage& item = *result.add_messages();
            item.set_id(message._messageId);
            item.set_role(message._role);
            item.set_content(message._content);
            item.set_timestamp(message._timestamp);
        }
        response->set_error_code(static_cast<int>(ErrorCode::SUCCESS));
        INF("AI 请求完成: method=GetSessionHistory, requestId={}", request->request_id());
    } catch (const chat2Data::Chat2DataException& error) {
        setError(response, error.getErrorCode());
    } catch (...) {
        setError(response, ErrorCode::AI_BUSINESS_ERROR);
    }
}

void AIServiceImpl::DeleteSession(google::protobuf::RpcController*,
        const rpc::DeleteSessionRequest* request,
        rpc::DeleteSessionResponse* response, google::protobuf::Closure* done) {
    //1.保证所有返回路径只完成一次回调，复用响应对象时清理上次结果。
    brpc::ClosureGuard guard(done);
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.删除用户指定的聊天会话，文件服务删文件前也使用此接口。
        _business->deleteSession(request->user_id(), request->chat_session_id());
        response->set_error_code(static_cast<int>(ErrorCode::SUCCESS));
        INF("AI 请求完成: method=DeleteSession, requestId={}", request->request_id());
    } catch (const chat2Data::Chat2DataException& error) {
        setError(response, error.getErrorCode());
    } catch (...) {
        setError(response, ErrorCode::AI_BUSINESS_ERROR);
    }
}

void AIServiceImpl::UpdateSessionFile(google::protobuf::RpcController*,
        const rpc::UpdateSessionFileRequest* request,
        rpc::UpdateSessionFileResponse* response, google::protobuf::Closure* done) {
    //1.保证所有返回路径只完成一次回调，复用响应对象时清理上次结果。
    brpc::ClosureGuard guard(done);
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.将用户上传的文件关联到本人的聊天会话。
        _business->updateSessionFile(request->user_id(), request->chat_session_id(), request->file_id());
        response->set_error_code(static_cast<int>(ErrorCode::SUCCESS));
        INF("AI 请求完成: method=UpdateSessionFile, requestId={}", request->request_id());
    } catch (const chat2Data::Chat2DataException& error) {
        setError(response, error.getErrorCode());
    } catch (...) {
        setError(response, ErrorCode::AI_BUSINESS_ERROR);
    }
}

void AIServiceImpl::SendMessage(google::protobuf::RpcController* controller,
        const rpc::SendMessageRequest* request,
        rpc::SendMessageResponse* response, google::protobuf::Closure* done) {
    //1.框架只借用本次请求、响应和控制器。退出方法时由 guard 完成一次 RPC 回调并发出响应头。
    brpc::ClosureGuard guard(done);
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.业务层确认归属后才创建流。工作线程只持有附件，不再访问本次 RPC 的对象。
        _business->sendMessage(*request, [controller]() {
            if (!controller) {
                throw chat2Data::Chat2DataException(ErrorCode::AI_STREAM_ERROR);
            }
            brpc::Controller& http = static_cast<brpc::Controller&>(*controller);
            if (!http.has_http_request()) {
                throw chat2Data::Chat2DataException(ErrorCode::AI_STREAM_ERROR);
            }
            AIBusiness::Stream stream = http.CreateProgressiveAttachment();
            if (!stream) {
                throw chat2Data::Chat2DataException(ErrorCode::AI_STREAM_ERROR);
            }
            http.http_response().set_content_type("text/event-stream");
            http.http_response().SetHeader("Cache-Control", "no-cache");
            return stream;
        });
    } catch (const chat2Data::Chat2DataException& error) {
        setError(response, error.getErrorCode());
    } catch (...) {
        setError(response, ErrorCode::AI_BUSINESS_ERROR);
    }
}

}  // namespace aiService
