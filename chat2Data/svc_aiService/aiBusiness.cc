#include <utility>

#include <bite_scaffold/json_util.h>
#include <bite_scaffold/log.h>

#include "aiBusiness.h"
#include "aimessageHandler.h"
#include "aiService.pb.h"
#include "../svc_dbService/dbConnMgr.h"
#include "chatSessionMgr.h"
#include "errorHandler.h"

namespace aiService {
namespace {

using chat2Data::Chat2DataException;
using chat2Data::ErrorCode;

/** @brief 校验用户、聊天或文件业务 ID，超过 VARCHAR(32) 的项目 ID 长度时抛参数异常。 */
void validateId(const std::string& id) {
    constexpr std::size_t MAX_ID_BYTES = 32;
    if (id.empty() || id.size() > MAX_ID_BYTES || id.find('\0') != std::string::npos) {
        throw Chat2DataException(ErrorCode::AI_INVALID_ARGUMENT);
    }
}

}  // namespace

AIBusiness::AIBusiness(std::shared_ptr<ai_chat_sdk::ChatSDK> sdk, std::shared_ptr<ChatSessionMgr> sessions,
                       std::shared_ptr<biterpc::SvcChannels> channels)
    : _chatSDK(std::move(sdk)), _sessions(std::move(sessions)), _channels(std::move(channels)) {
    if (!_chatSDK || !_sessions || !_channels) {
        throw Chat2DataException(ErrorCode::AI_INVALID_ARGUMENT);
    }
}

std::vector<ai_chat_sdk::ModelInfo> AIBusiness::getModels() const {
    return _chatSDK->getAvailableModels();
}

ChatSessionInfo AIBusiness::createSession(const std::string& userId, const std::string& model,
                                         const std::string& type, const std::string& connection) {
    //1.区分 Excel、SQLite 和 MySQL。前端传入的是当前连接的配置对象，不包含外层 database。
    validateId(userId);
    constexpr std::size_t MAX_TEXT_BYTES = 65535;  // MySQL TEXT 按字节限制容量。
    if (model.empty() || (type != "excel" && type != "database") || connection.size() > MAX_TEXT_BYTES
        || (type == "excel" && !connection.empty())) {
        throw Chat2DataException(ErrorCode::AI_INVALID_ARGUMENT);
    }
    ChatSessionInfo info;
    info._userId = userId;
    info._sessionType = type;
    info._model = model;
    if (type == "database") {
        Json::Value config;
        std::string error;
        if (!bitejson::unserialize(connection, &config, &error) || !config.isObject()) {
            throw Chat2DataException(ErrorCode::AI_JSON_ERROR);
        }
        if (config.isMember("fileId")) {
            // SQLite 重连只用业务文件 ID，不能混入 MySQL 主机地址。
            if (!config["fileId"].isString() || config.isMember("host")
                || (config.isMember("readonly") && !config["readonly"].isBool())) {
                throw Chat2DataException(ErrorCode::AI_INVALID_ARGUMENT);
            }
            info._fileId = config["fileId"].asString();
            validateId(info._fileId);
        } else if (!config["host"].isString() || !config["port"].isInt() || !config["name"].isString()
                   || config["port"].type() == Json::realValue || !config["username"].isString()
                   || !config["password"].isString() || (config.isMember("charset") && !config["charset"].isString())) {
            // 按网关重连时读取的类型保存配置，避免把无法恢复的连接写入会话。
            throw Chat2DataException(ErrorCode::AI_INVALID_ARGUMENT);
        }
        info._dbConnectionInfo = connection;
    }

    //2.只使用已初始化的模型。SDK 创建的 ID 和时间直接作为两份记录的共同标识和时间。
    bool available = false;  // true 表示模型已成功初始化。
    for (const ai_chat_sdk::ModelInfo& item : getModels()) {
        if (item._name == model) {
            available = true;
            break;
        }
    }
    if (!available) {
        throw Chat2DataException(ErrorCode::AI_MODEL_NOT_AVAILABLE);
    }
    info._chatSessionId = _chatSDK->createSession(model);
    if (info._chatSessionId.empty()) {
        throw Chat2DataException(ErrorCode::AI_SESSION_CREATE_ERROR);
    }

    //3.MySQL 未写入时清理刚创建的 SDK 记录。提交后的缓存故障必须保留两份持久化数据。
    try {
        std::shared_ptr<ai_chat_sdk::Session> session = _chatSDK->getSession(info._chatSessionId);
        if (!session) {
            throw Chat2DataException(ErrorCode::AI_SESSION_READ_ERROR);
        }
        info._createdAt = session->created_at;
        info._updatedAt = session->updated_at;
        _sessions->saveChatSession(info);//保存到数据库
    } catch (const Chat2DataException& error) {
        if (error.getErrorCode() != ErrorCode::AI_REDIS_ERROR && !_chatSDK->deleteSession(info._chatSessionId)) {
            ERR("新建会话失败后无法清理 SDK 记录: chatSessionId={}", info._chatSessionId);
        }
        throw;
    }
    return info;
}

std::vector<ChatSessionInfo> AIBusiness::getSessions(const std::string& userId) {
    validateId(userId);
    return _sessions->getChatSessionsByUserId(userId);
}

ChatSessionInfo AIBusiness::getChatSessionById(const std::string& userId, const std::string& chatSessionId) {
    //1.一次查询取得元数据，未找到与存储故障分别处理。
    validateId(userId);
    validateId(chatSessionId);
    std::optional<ChatSessionInfo> info = _sessions->getChatSessionById(chatSessionId);
    if (!info) {
        throw Chat2DataException(ErrorCode::AI_SESSION_NOT_FOUND);
    }

    //2.ChatSDK 没有用户字段，任何读取消息或修改会话的操作都必须先通过这里。
    if (!_sessions->isSessionOwner(*info, userId)) {
        WRN("拒绝跨用户访问: userId={}, chatSessionId={}", userId, chatSessionId);
        throw Chat2DataException(ErrorCode::AI_ACCESS_DENIED);
    }
    return *info;
}

ChatSessionHistory AIBusiness::getSessionHistory(const std::string& userId, const std::string& chatSessionId) {
    std::unique_lock<std::mutex> lock = lockSession(chatSessionId);
    //1.先核对归属，再让 SDK 从内存或 SQLite 加载完整会话。
    ChatSessionHistory history;
    history._session = getChatSessionById(userId, chatSessionId);
    std::shared_ptr<ai_chat_sdk::Session> session = _chatSDK->getSession(chatSessionId);
    if (!session) {
        throw Chat2DataException(ErrorCode::AI_SESSION_READ_ERROR);
    }

    //2.保持 SDK 返回的顺序，同一秒内发送的多条消息也不会被重新排序。
    for (const ai_chat_sdk::Message& message : session->messages) {
        ChatMessageInfo item;
        item._messageId = message.id;
        item._chatSessionId = chatSessionId;
        item._role = message.role;
        item._content = message.content;
        item._timestamp = message.timestamp;
        history._messages.push_back(std::move(item));
    }
    return history;
}

void AIBusiness::deleteSession(const std::string& userId, const std::string& chatSessionId) {
    std::unique_lock<std::mutex> lock = lockSession(chatSessionId);
    //1.数据库删除失败保留 SDK 会话。仅在提交后的缓存失效失败时继续清理消息。
    const ChatSessionInfo info = getChatSessionById(userId, chatSessionId);
    bool cacheFailed = false;  // true 表示 MySQL 已提交，但仍需向调用方报告缓存故障。
    try {
        _sessions->deleteChatSession(info);
    } catch (const Chat2DataException& error) {
        if (error.getErrorCode() != ErrorCode::AI_REDIS_ERROR) {
            throw;
        }
        cacheFailed = true;
    }

    //2.SDK 同时清理内存会话和 SQLite 历史消息。直接删除跨越两个数据库，失败时记录待核对的 ID。
    if (!_chatSDK->deleteSession(chatSessionId)) {
        ERR("MySQL 已删除，SDK 消息清理失败: chatSessionId={}", chatSessionId);
        throw Chat2DataException(ErrorCode::AI_SESSION_DELETE_ERROR);
    }
    if (cacheFailed) {
        throw Chat2DataException(ErrorCode::AI_REDIS_ERROR);
    }
}

void AIBusiness::updateSessionFile(const std::string& userId, const std::string& chatSessionId,
                                   const std::string& fileId) {
    std::unique_lock<std::mutex> lock = lockSession(chatSessionId);
    //1.MySQL 连接没有文件。SQLite 在创建时已经绑定，只接受同一个文件的重复请求。
    validateId(fileId);
    const ChatSessionInfo info = getChatSessionById(userId, chatSessionId);
    if (info._sessionType == "database" && info._fileId != fileId) {
        throw Chat2DataException(ErrorCode::AI_FILE_MISMATCH);
    }

    //2.在数据层事务中锁定文件并确认其归属，避免检查之后文件被并发删除。
    _sessions->updateSessionFile(info, fileId);
}

std::unique_lock<std::mutex> AIBusiness::lockSession(const std::string& id) {
    //1.同一聊天的读取、删除、绑定与发送不能并发修改 SDK 返回的共享会话。
    // 这把锁只保护同步操作。发送线程在登记后由任务表标记占用，不会跨线程释放互斥锁。
    std::unique_lock<std::mutex> lock(_sessionLocks[std::hash<std::string>()(id) % LOCK_COUNT]);
    std::lock_guard<std::mutex> guard(_workerMutex);

    //2.只回收已完成业务的线程。释放 future 会等待最后的流写入完成，不等待仍在进行的模型调用。
    std::map<std::string, SendTask>::iterator worker = _workers.begin();
    while (worker != _workers.end()) {
        if (worker->second._finished.load() || !worker->second._thread.valid()) {
            worker = _workers.erase(worker);
        } else {
            ++worker;
        }
    }
    if (_workers.count(id) != 0) {
        throw Chat2DataException(ErrorCode::AI_SESSION_BUSY);
    }
    return lock;
}

void AIBusiness::sendMessage(const chat2Data::AiService::SendMessageRequest& request,
                              const std::function<Stream()>& openStream) {
    //1.只在业务入口检查发送条件。登录会话用于下游鉴权，聊天会话决定可以读取的消息和数据来源。
    const std::string& id = request.chat_session_id();
    std::unique_lock<std::mutex> lock = lockSession(id);
    if (request.session_id().empty() || request.message().empty()) {
        throw Chat2DataException(ErrorCode::AI_INVALID_ARGUMENT);
    }
    ChatSessionInfo info = getChatSessionById(request.user_id(), id);
    if (request.chat_type() == "plain") {
        if (info._sessionType != "excel" || !info._fileId.empty()) {
            throw Chat2DataException(ErrorCode::AI_FILE_MISMATCH);
        }
    } else if (request.chat_type() == "excel") {
        if (info._sessionType != "excel" || info._fileId.empty() || info._fileId != request.file_id()
            || request.db_type() != chat2Data::AiService::EXCEL) {
            throw Chat2DataException(ErrorCode::AI_FILE_MISMATCH);
        }
    } else if (request.chat_type() == "database") {
        // SQLite 会话在创建时已绑定文件。普通数据库请求不能指定共享的 Excel 连接。
        const chat2Data::AiService::DataType type = info._fileId.empty()
            ? chat2Data::AiService::MYSQL : chat2Data::AiService::SQLITE;
        if (info._sessionType != "database" || request.db_type() != type || request.db_connect_id().empty()
            || request.db_connect_id() == databaseService::EXCEL_DEFAULT_CONN_ID) {
            throw Chat2DataException(ErrorCode::AI_INVALID_ARGUMENT);
        }
    } else {
        throw Chat2DataException(ErrorCode::AI_INVALID_ARGUMENT);
    }

    //2.复制依赖和请求，避免 RPC 回调结束后线程仍访问请求指针。显式指定 async，禁止推迟到等待时才执行。
    Stream stream = openStream();
    const std::shared_ptr<ai_chat_sdk::ChatSDK> sdk = _chatSDK;
    const std::shared_ptr<ChatSessionMgr> sessions = _sessions;
    const std::shared_ptr<biterpc::SvcChannels> channels = _channels;
    std::lock_guard<std::mutex> guard(_workerMutex);
    SendTask& worker = _workers[id];
    // 完成标记由任务表持有，关闭服务时会先等待线程退出，再释放标记。
    std::atomic<bool>& finished = worker._finished;
    worker._thread = std::async(std::launch::async, [sdk, sessions, channels, request, info, stream,
                                                   &finished]() mutable {
        ErrorCode code = ErrorCode::SUCCESS;
        try {
            //3.每次回调发送一个增量。SSE 用空行分隔事件，正文换行需要为下一行补上 data 前缀。
            const AIMessageHandler::WriteCallback writeChunk = [&stream](const std::string& text) {
                std::string event = "data: ";
                for (std::size_t i = 0; i < text.size(); ++i) {
                    if (text[i] == '\r' || text[i] == '\n') {
                        if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') {
                            ++i;
                        }
                        event += "\ndata: ";
                    } else {
                        event += text[i];
                    }
                }
                event += "\n\n";
                // Write 返回非零说明分块没有写入，立即停止后续分析。
                if (stream->Write(event.data(), event.size()) != 0) {
                    throw Chat2DataException(ErrorCode::AI_STREAM_ERROR);
                }
            };
            AIMessageHandler handler(sdk, channels);
            handler.sendMessage(request, writeChunk);

            //4.使用 SDK 实际保存的总数和时间。首条用户原文由会话管理器截取前 20 个字符。
            const std::shared_ptr<ai_chat_sdk::Session> session = sdk->getSession(info._chatSessionId);
            if (!session || session->messages.empty()) {
                throw Chat2DataException(ErrorCode::AI_SESSION_READ_ERROR);
            }
            if (info._title.empty()) {
                info._title = session->messages.front().content;
            }
            info._messageCount = static_cast<std::int32_t>(session->messages.size());
            info._updatedAt = session->updated_at;
            sessions->saveChatSession(info);

            INF("消息发送完成: requestId={}, chatSessionId={}, count={}",
                request.request_id(), info._chatSessionId, info._messageCount);
        } catch (const Chat2DataException& error) {
            code = error.getErrorCode();
        } catch (...) {
            code = ErrorCode::AI_BUSINESS_ERROR;
        }

        //5.客户端收到结束标记后可能立即读取历史。先解除占用，此后线程只操作响应流。
        finished.store(true);
        std::string event = "data: [DONE]\n\n";
        if (code != ErrorCode::SUCCESS) {
            ERR("消息发送失败: requestId={}, chatSessionId={}, code={}",
                request.request_id(), info._chatSessionId, static_cast<int>(code));
            // 断开的连接不再重试写入。其他失败只发错误事件，不能再追加成功标记。
            if (code == ErrorCode::AI_STREAM_ERROR) {
                stream.reset();
                return;
            }
            event = "data: {\"error\":" + Json::valueToQuotedString(chat2Data::error2String(code).c_str()) + "}\n\n";
        }
        if (stream->Write(event.data(), event.size()) != 0) {
            WRN("无法发送流式结束事件: requestId={}", request.request_id());
        }
        // 主动释放最后一个工作线程引用，不能等到下一次清理 future 时才关闭 HTTP 响应。
        stream.reset();
    });
}

}  // namespace aiService
