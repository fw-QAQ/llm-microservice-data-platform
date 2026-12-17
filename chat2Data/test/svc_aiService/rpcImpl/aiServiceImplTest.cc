#include <memory>
#include <string>
#include <vector>

#include <ChatSDK.h>
#include <DataManager.h>
#include <bite_scaffold/rpc.h>
#include <gtest/gtest.h>

#include "aiBusiness.h"
#include "aiServer.h"
#include "aiServiceBuilder.h"
#include "aiServiceImpl.h"
#include "chatSessionData.h"
#include "chatSessionMgr.h"
#include "testSupport.h"

namespace aiService {
namespace {

namespace rpc = chat2Data::AiService;
using chat2Data::ErrorCode;
using fileService::test::expectError;

// 启动前拒绝缺失的业务对象和非法端口，不需要数据库或注册中心。
TEST(AIServiceTest, RejectsInvalidDependencies) {
    //1.未注入业务对象时不能创建 RPC 入口。
    expectError([] { AIServiceImpl service(nullptr); }, ErrorCode::AI_INVALID_ARGUMENT);
    expectError([] { AIBusiness business(nullptr, nullptr, nullptr); }, ErrorCode::AI_INVALID_ARGUMENT);

    //2.端口不合法时提前退出，未装配的服务不能报告已监听。
    AIServiceBuilder builder;
    expectError([&] { builder.setPort(-1).build(); }, ErrorCode::AI_INVALID_ARGUMENT);
    AIServiceServer server;
    EXPECT_FALSE(server.isRunning());
    expectError([&] { server.start(); }, ErrorCode::AI_SERVER_NOT_RUNNING);
}

// 复用文件测试的独立 MySQL 库和 Redis 连接。缺少 CHAT2DATA_MYSQL_PASSWORD 或
// CHAT2DATA_REDIS_PASSWORD 时由基类跳过。只初始化本地模型配置，不发起推理请求。
class AIServiceImplTest : public fileService::test::DataTest {
protected:
    /** @brief 初始化会话数据、缓存和真实 ChatSDK。依赖失败时终止当前用例。 */
    void SetUp() override {
        //1.文件元数据和会话元数据共用同一个测试库，外键由 ODB 建表脚本创建。
        DataTest::SetUp();
        if (IsSkipped() || HasFatalFailure()) {
            return;
        }
        _data = std::make_shared<ChatSessionData>(_database, _redis);
        _sessions = std::make_shared<ChatSessionMgr>(_data, _fileData);

        //2.每个用例独占 SQLite 文件，允许关闭后重新加载历史消息。
        _path = _directory + "/chat.db";
        _model = std::make_shared<ai_chat_sdk::OllamaConfig>();
        _model->model_name = "local";
        _model->model_desc = "本机测试模型";
        _model->endpoint = "http://127.0.0.1:1";
        _sdk = std::make_shared<ai_chat_sdk::ChatSDK>(_path, ai_chat_sdk::SessionIdFormat::COMPACT);
        ASSERT_TRUE(_sdk->initModels({_model}));
        _ai = std::make_shared<AIBusiness>(_sdk, _sessions, _channels);
        _rpc = std::make_unique<AIServiceImpl>(_ai);
    }

    /** @brief 回收本用例的缓存和 SQLite 句柄，文件、临时目录和测试库由基类清理。 */
    void TearDown() override {
        //1.失败中断的用例也可能已回填缓存，只清除自身创建的键。
        if (_sdk) {
            for (const std::string& id : _sdk->getSessionList()) {
                EXPECT_NO_THROW(_data->deleteChatSessionCache(id));
                // 测试提前失败时也先清理关联，避免基类按文件行锁校验时遇到残留会话。
                if (_data->getChatSessionById(id)) {
                    EXPECT_NO_THROW(_ai->deleteSession(_userId, id));
                }
            }
        }

        //2.先释放持有 SDK 的上层对象，避免删除仍在使用的临时库。
        _rpc.reset();
        _ai.reset();
        _sdk.reset();
        DataTest::TearDown();
    }

    std::string _path;  // 测试专用 SQLite 文件。
    std::shared_ptr<ai_chat_sdk::OllamaConfig> _model;  // 本地模型配置。
    std::shared_ptr<ai_chat_sdk::ChatSDK> _sdk;  // 真实会话和消息存储。
    std::shared_ptr<ChatSessionData> _data;  // 直接检查数据库和缓存。
    std::shared_ptr<ChatSessionMgr> _sessions;  // 测试写入和回填。
    std::shared_ptr<AIBusiness> _ai;  // 按用户隔离的业务入口。
    std::unique_ptr<AIServiceImpl> _rpc;  // 直接调用生成协议对应的实现。
};

// 创建后两份记录共享同一个短 ID，列表查询不会回填，单条读取回填三天，保存时清除旧值。
TEST_F(AIServiceImplTest, CreationAndCache) {
    //1.获取模型并通过 RPC 创建空会话。
    rpc::GetModelsRequest models;
    rpc::GetModelsResponse available;
    _rpc->GetModels(nullptr, &models, &available, nullptr);
    ASSERT_EQ(available.result().models_size(), 1);
    EXPECT_EQ(available.result().models(0).desc(), "本机测试模型");
    rpc::CreateChatSessionRequest request;
    request.set_request_id("create");
    request.set_user_id(_userId);
    request.set_model(available.result().models(0).name());
    request.set_session_type("excel");
    rpc::CreateChatSessionResponse response;
    _rpc->CreateSession(nullptr, &request, &response, nullptr);
    ASSERT_EQ(response.error_code(), 0);
    EXPECT_EQ(response.request_id(), "create");
    const std::string id = response.result().session().chat_session_id();
    ASSERT_EQ(id.size(), 32U);
    ASSERT_TRUE(_sdk->getSession(id));
    ASSERT_EQ(_ai->getSessions(_userId).size(), 1U);
    EXPECT_FALSE(_data->getChatSessionFromCache(id));

    //2.首次读取后检查 Redis Hash 的有效期和缓存内容。
    ChatSessionInfo info = _ai->getChatSessionById(_userId, id);
    ASSERT_TRUE(_data->getChatSessionFromCache(id));
    constexpr long long THREE_DAYS = 3 * 24 * 60 * 60;
    const long long ttl = _redis->ttl("chat_session:" + id);
    EXPECT_GE(ttl, THREE_DAYS - 5);
    EXPECT_LE(ttl, THREE_DAYS);

    //3.首条消息包含多字节字符，截取后仍能从列表读取完整的 20 个字符。
    const std::string title = "123456789012345678中🌏";
    info._title = title + "后续";
    info._messageCount = 1;
    ++info._updatedAt;
    _sessions->saveChatSession(info);
    EXPECT_FALSE(_data->getChatSessionFromCache(id));
    rpc::GetSessionsRequest list;
    list.set_user_id(_userId);
    rpc::GetSessionsResponse result;
    _rpc->GetSessions(nullptr, &list, &result, nullptr);
    ASSERT_EQ(result.result().sessioninfo_size(), 1);
    EXPECT_EQ(result.result().sessioninfo(0).first_user_message_content(), title);
    EXPECT_EQ(result.result().sessioninfo(0).message_count(), 1);
    EXPECT_EQ(result.result().sessioninfo(0).updated_at(), info._updatedAt);
}

// 跨用户读写全部拒绝，同一秒的历史消息按插入顺序恢复，删除时 SDK 级联清除消息。
TEST_F(AIServiceImplTest, HistoryAndOwnership) {
    //1.通过 SDK 的数据接口准备历史消息，重新打开 SQLite 模拟重启。
    const std::string connection = R"({"host":"db","port":3306,"name":"data","username":"test","password":""})";
    const ChatSessionInfo info = _ai->createSession(_userId, "local", "database", connection);
    const std::string& id = info._chatSessionId;
    ai_chat_sdk::DataManager storage(_path);
    ai_chat_sdk::Message first("user", "有几行");
    first.id = "user-message";
    ai_chat_sdk::Message second("assistant", "两行");
    second.id = "answer";
    second.timestamp = first.timestamp;
    ASSERT_TRUE(storage.insertMessage(id, first));
    ASSERT_TRUE(storage.insertMessage(id, second));
    _sdk = std::make_shared<ai_chat_sdk::ChatSDK>(_path, ai_chat_sdk::SessionIdFormat::COMPACT);
    ASSERT_TRUE(_sdk->initModels({_model}));
    _ai = std::make_shared<AIBusiness>(_sdk, _sessions, _channels);
    _rpc = std::make_unique<AIServiceImpl>(_ai);

    //2.会话归属在调用 SDK 之前验证，错误响应不能残留之前的消息或重连信息。
    EXPECT_TRUE(_ai->getSessions("other").empty());
    expectError([&] { _ai->deleteSession("other", id); }, ErrorCode::AI_ACCESS_DENIED);
    expectError([&] { _ai->updateSessionFile("other", id, "file"); }, ErrorCode::AI_ACCESS_DENIED);
    rpc::GetSessionHistoryRequest request;
    request.set_user_id("other");
    request.set_chat_session_id(id);
    rpc::GetSessionHistoryResponse history;
    history.mutable_result()->set_db_connection_info("old");
    _rpc->GetSessionHistory(nullptr, &request, &history, nullptr);
    EXPECT_EQ(history.error_code(), static_cast<int>(ErrorCode::AI_ACCESS_DENIED));
    EXPECT_FALSE(history.has_result());

    //3.本人可以恢复连接并按顺序读取两条消息。
    request.set_user_id(_userId);
    _rpc->GetSessionHistory(nullptr, &request, &history, nullptr);
    ASSERT_EQ(history.error_code(), 0);
    EXPECT_EQ(history.result().db_connection_info(), connection);
    ASSERT_EQ(history.result().messages_size(), 2);
    EXPECT_EQ(history.result().messages(0).id(), first.id);
    EXPECT_EQ(history.result().messages(1).content(), second.content);

    //4.删除后检查 MySQL、Redis 和 SQLite，再次读取返回未找到。
    rpc::DeleteSessionRequest deletion;
    deletion.set_user_id(_userId);
    deletion.set_chat_session_id(id);
    rpc::DeleteSessionResponse response;
    _rpc->DeleteSession(nullptr, &deletion, &response, nullptr);
    EXPECT_EQ(response.error_code(), 0);
    EXPECT_FALSE(_data->getChatSessionById(id));
    EXPECT_FALSE(_data->getChatSessionFromCache(id));
    EXPECT_FALSE(storage.getSession(id));
    EXPECT_TRUE(storage.getMessagesBySessionId(id).empty());
    expectError([&] { _ai->getSessionHistory(_userId, id); }, ErrorCode::AI_SESSION_NOT_FOUND);
}

// SQLite 在创建时校验并绑定已有文件，Excel 由 RPC 绑定，删除后只清空快捷入口。
TEST_F(AIServiceImplTest, FileBindingAndCompensation) {
    //1.模拟两个已上传文件，借用他人文件创建失败后，SDK 不应留下孤立会话。
    const std::string sheet = makeFile()._fileId;
    const std::string db = makeFile("数据.db", ".db")._fileId;
    ASSERT_TRUE(_fileData->updateFastDfsFileId(sheet, "uploaded"));
    ASSERT_TRUE(_fileData->updateFastDfsFileId(db, "uploaded"));
    const std::string config = "{\"fileId\":\"" + db + "\"}";
    expectError([&] { _ai->createSession("other", "local", "database", config); }, ErrorCode::AI_ACCESS_DENIED);
    EXPECT_TRUE(_sdk->getSessionList().empty());
    const ChatSessionInfo sqlite = _ai->createSession(_userId, "local", "database", config);
    EXPECT_EQ(sqlite._fileId, db);
    _ai->updateSessionFile(_userId, sqlite._chatSessionId, db);
    expectError([&] { _ai->updateSessionFile(_userId, sqlite._chatSessionId, sheet); }, ErrorCode::AI_FILE_MISMATCH);

    //2.先绑定会话，再调用文件服务维护 Excel 快捷入口。
    const ChatSessionInfo excel = _ai->createSession(_userId, "local", "excel", "");
    rpc::UpdateSessionFileRequest request;
    request.set_user_id(_userId);
    request.set_file_id(sheet);
    request.set_chat_session_id(excel._chatSessionId);
    rpc::UpdateSessionFileResponse response;
    _rpc->UpdateSessionFile(nullptr, &request, &response, nullptr);
    ASSERT_EQ(response.error_code(), 0);
    _business->handleFileChatSessionMap(_userId, sheet, excel._chatSessionId);
    EXPECT_EQ(_ai->getSessionHistory(_userId, excel._chatSessionId)._session._fileId, sheet);
    EXPECT_EQ(_business->getFileInfo(_userId, sheet)._chatSessionId, excel._chatSessionId);

    //3.删会话保留文件。文件层必须等 SDK 清理完成后才能删库中的文件记录。
    _ai->deleteSession(_userId, excel._chatSessionId);
    EXPECT_TRUE(_business->getFileInfo(_userId, sheet)._chatSessionId.empty());
    // 如果直接依赖外键级联，文件服务将拿不到清理 SQLite 消息所需的聊天 ID。
    expectError([&] { _fileData->deleteFileInfoById(db, "uploaded"); }, ErrorCode::FILE_CONCURRENT_MODIFICATION);
    _ai->deleteSession(_userId, sqlite._chatSessionId);
    EXPECT_FALSE(_sdk->getSession(sqlite._chatSessionId));
    ASSERT_TRUE(_fileData->deleteFileInfoById(db, "uploaded"));
    EXPECT_FALSE(_data->getChatSessionById(sqlite._chatSessionId));
}

// 参数、模型和损坏的缓存分别报告错误，发送前被拒绝的请求不会写消息。
TEST_F(AIServiceImplTest, InvalidRequestsAndBrokenCache) {
    //1.无法恢复的配置和未启用的模型都不能创建会话。
    expectError([&] { _ai->createSession(_userId, "missing", "excel", ""); }, ErrorCode::AI_MODEL_NOT_AVAILABLE);
    expectError([&] { _ai->createSession(_userId, "local", "database", "{"); }, ErrorCode::AI_JSON_ERROR);
    expectError([&] { _ai->createSession(_userId, "local", "plain", ""); }, ErrorCode::AI_INVALID_ARGUMENT);
    EXPECT_TRUE(_sdk->getSessionList().empty());

    //2.模拟非法 JSON 和错误的 Redis 键类型，不能把后端错误当成缓存未命中。
    const std::string id = _ai->createSession(_userId, "local", "excel", "")._chatSessionId;
    const std::string key = "chat_session:" + id;
    _redis->hset(key, "title", "{");
    expectError([&] { _ai->getSessionHistory(_userId, id); }, ErrorCode::AI_JSON_ERROR);
    _redis->set(key, "wrong-type");
    expectError([&] { _ai->getSessionHistory(_userId, id); }, ErrorCode::AI_REDIS_ERROR);

    //3.缺少消息时在建立流之前返回参数异常，越权时拒绝访问。
    rpc::SendMessageRequest request;
    request.set_chat_session_id(id);
    rpc::SendMessageResponse response;
    _rpc->SendMessage(nullptr, &request, &response, nullptr);
    EXPECT_EQ(response.error_code(), static_cast<int>(ErrorCode::AI_INVALID_ARGUMENT));
    request.set_user_id("other");
    request.set_session_id("login");
    request.set_chat_type("plain");
    request.set_message("hello");
    _data->deleteChatSessionCache(id);
    _rpc->SendMessage(nullptr, &request, &response, nullptr);
    EXPECT_EQ(response.error_code(), static_cast<int>(ErrorCode::AI_ACCESS_DENIED));
    request.set_user_id(_userId);
    request.set_chat_type("excel");
    request.set_file_id("unbound");
    _rpc->SendMessage(nullptr, &request, &response, nullptr);
    EXPECT_EQ(response.error_code(), static_cast<int>(ErrorCode::AI_FILE_MISMATCH));
    EXPECT_TRUE(_sdk->getSession(id)->messages.empty());
}

}  // namespace
}  // namespace aiService
