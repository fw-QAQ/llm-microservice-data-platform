#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <bite_scaffold/etcd.h>
#include <bite_scaffold/json_util.h>
#include <bite_scaffold/log.h>
#include <bite_scaffold/rpc.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/progressive_attachment.h>
#include <brpc/server.h>
#include <gtest/gtest.h>
#include <httplib.h>

#include "aiService.pb.h"
#include "errorHandler.h"
#include "gatewayServiceImpl.h"
#include "userService.pb.h"

namespace GatewayService {
namespace {

namespace ai = chat2Data::AiService;
namespace user = chat2Data::userService;

// 仅接受测试会话，故意让真实用户 ID 和网页提交的 userId 不同。
class TestUserService : public user::UserService {
public:
    /** @brief 为有效会话返回 owner，记录调用次数以检查请求校验顺序。 */
    void IsSessionValid(google::protobuf::RpcController*, const user::IsSessionValidRequest* request,
        user::IsSessionValidResponse* response, google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        ++_calls;
        response->set_is_valid(request->session_id() == "session");
        if (response->is_valid()) {
            response->set_user_id("owner");
        }
    }

    std::atomic<int> _calls{0};  // RPC 线程写入，HTTP 测试线程读取。
};

// 按 RPC 参数返回不同的测试数据，覆盖六个接口及后端故障，不依赖在线模型。
class TestAIService : public ai::AIService {
public:
    /** @brief 返回一个模型，或模拟空列表及通信中断。 */
    void GetModels(google::protobuf::RpcController* controller, const ai::GetModelsRequest* request,
                   ai::GetModelsResponse* response, google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        ++_calls;
        if (request->request_id() == "offline") {
            controller->SetFailed("模拟网络故障");
        } else if (request->request_id() != "empty") {
            ai::ModelInfo& model = *response->mutable_result()->add_models();
            model.set_name("local");
            model.set_desc("本地模型");
        }
    }

    /** @brief 核对用户身份、默认场景和数据库配置，模拟后端缺少创建结果。 */
    void CreateSession(google::protobuf::RpcController*, const ai::CreateChatSessionRequest* request,
                       ai::CreateChatSessionResponse* response, google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        ++_calls;
        EXPECT_EQ(request->user_id(), "owner");
        EXPECT_EQ(request->model(), "local");
        if (request->request_id() == "missing") {
            return;
        }
        if (request->request_id() == "database") {
            EXPECT_EQ(request->session_type(), "database");
            EXPECT_EQ(request->db_connection_info(), R"({"fileId":"db"})");
        } else {
            EXPECT_EQ(request->session_type(), "excel");
            EXPECT_TRUE(request->db_connection_info().empty());
        }
        ai::CreateChatSessionData& session = *response->mutable_result()->mutable_session();
        session.set_chat_session_id("chat");
        session.set_model(request->model());
    }

    /** @brief 返回包含大时间戳和重连信息的会话，供测试检查摘要字段选择。 */
    void GetSessions(google::protobuf::RpcController*, const ai::GetSessionsRequest* request,
                     ai::GetSessionsResponse* response, google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        ++_calls;
        EXPECT_EQ(request->user_id(), "owner");
        if (request->request_id() == "empty") {
            return;
        }
        ai::SessionInfo& session = *response->mutable_result()->add_sessioninfo();
        session.set_id("chat");
        session.set_model("local");
        session.set_title("统计");
        session.set_created_at(4000000000LL);
        session.set_updated_at(4000000001LL);
        session.set_message_count(2);
        session.set_first_user_message_content("有几行");
        session.set_session_type("database");
        session.set_db_connection_info(R"({"fileId":"db"})");
    }

    /** @brief 分别模拟数据库会话历史和未发送消息的 Excel 会话。 */
    void GetSessionHistory(google::protobuf::RpcController*, const ai::GetSessionHistoryRequest* request,
                           ai::GetSessionHistoryResponse* response, google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        ++_calls;
        EXPECT_EQ(request->user_id(), "owner");
        EXPECT_EQ(request->chat_session_id(), "chat");
        if (request->request_id() == "missing") {
            return;
        }
        ai::GetSessionHistoryResult& history = *response->mutable_result();
        if (request->request_id() == "empty") {
            history.set_session_type("excel");
            history.set_file_id("sheet");
            return;
        }
        history.set_session_type("database");
        if (request->request_id() == "legacy") {
            history.set_file_id("db");
        }
        history.set_db_connection_info(R"({"fileId":"db"})");
        ai::HistoryMessage& item = *history.add_messages();
        item.set_id("first");
        item.set_role("user");
        item.set_content("有几行");
        item.set_timestamp(4000000000LL);
    }

    /** @brief 核对聊天 ID 与鉴权结果，模拟用户无权删除时的业务错误。 */
    void DeleteSession(google::protobuf::RpcController*, const ai::DeleteSessionRequest* request,
                       ai::DeleteSessionResponse* response, google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        ++_calls;
        EXPECT_EQ(request->user_id(), "owner");
        EXPECT_EQ(request->chat_session_id(), "chat");
        if (request->request_id() == "denied") {
            response->set_error_code(static_cast<int>(chat2Data::ErrorCode::AI_ACCESS_DENIED));
            response->set_error_msg("无权删除");
        }
    }

    /** @brief 用真实 brpc HTTP 入口检查鉴权及协议字段，模拟正常推送、开流前拒绝和流内错误。 */
    void SendMessage(google::protobuf::RpcController* controller, const ai::SendMessageRequest* request,
                     ai::SendMessageResponse* response, google::protobuf::Closure* done) override {
        //1.检查请求使用鉴权结果和正确的模型场景。
        brpc::ClosureGuard guard(done);
        ++_calls;
        brpc::Controller& http = static_cast<brpc::Controller&>(*controller);
        ASSERT_TRUE(http.has_http_request());
        EXPECT_EQ(http.http_request().method(), brpc::HTTP_METHOD_POST);
        EXPECT_EQ(http.http_request().content_type(), "application/json");
        EXPECT_FALSE(http.http_request().GetHeader("Content-Encoding"));
        EXPECT_EQ(request->user_id(), "owner");
        EXPECT_EQ(request->session_id(), "session");
        EXPECT_EQ(request->chat_session_id(), "chat");
        EXPECT_EQ(request->message(), "统计\n人数");
        const std::string id = request->request_id();
        if (id == "denied") {
            response->set_error_code(static_cast<int>(chat2Data::ErrorCode::AI_ACCESS_DENIED));
            response->set_error_msg("无权访问");
            return;
        }
        if (id == "sheet") {
            EXPECT_EQ(request->chat_type(), "excel");
            EXPECT_EQ(request->file_id(), "report");
            EXPECT_EQ(request->db_type(), ai::EXCEL);
        } else if (id == "mysql" || id == "sqlite" || id == "legacy") {
            EXPECT_EQ(request->chat_type(), "database");
            EXPECT_EQ(request->db_connect_id(), "connection");
            EXPECT_EQ(request->table_name(), "people,orders");
            EXPECT_EQ(request->db_type(), id == "mysql" ? ai::MYSQL : ai::SQLITE);
        } else {
            EXPECT_EQ(request->chat_type(), "plain");
        }

        //2.完成 RPC 后只持有流。刻意在两个写入之间拆开事件，网关不能改写正文。
        http.http_response().set_content_type("text/event-stream; charset=utf-8");
        butil::intrusive_ptr<brpc::ProgressiveAttachment> stream = http.CreateProgressiveAttachment();
        ASSERT_TRUE(stream);
        guard.release()->Run();
        if (id == "failed") {
            const std::string error = "data: {\"error\":\"模型中断\"}\n\n";
            EXPECT_EQ(stream->Write(error.data(), error.size()), 0);
            return;
        }
        const std::string first = "data: 第一行\ndata:  第二行\n\n";
        ASSERT_EQ(stream->Write(first.data(), first.size()), 0);
        if (id == "plain") {
            // 浏览器收到第一条后才发后半段。若网关缓存整个响应，这里会超时。
            EXPECT_EQ(_received.get_future().wait_for(std::chrono::seconds(4)), std::future_status::ready);
        }
        const std::string middle = "data: <SQ";
        const std::string last = "L_START>查询<SQL_END>\n\ndata: [DONE]\n\n";
        EXPECT_EQ(stream->Write(middle.data(), middle.size()), 0);
        EXPECT_EQ(stream->Write(last.data(), last.size()), 0);
    }

    std::promise<void> _received;  // 测试客户端收到首条完整事件后通知服务端。
    std::atomic<int> _calls{0};  // 验证请求被拒绝后没有调用 AI 服务。
};

// 通过本机 HTTP 和 brpc 验证完整路由，服务发现直接登记测试地址，不访问 Etcd。
class GatewayAITest : public testing::Test {
protected:
    /** @brief 启动两个测试 RPC 和真实网关，使用非默认服务名检查配置传递。 */
    void SetUp() override {
        //1.在本机同一端口启动鉴权和 AI 测试服务。
        bitelog::g_logger = spdlog::default_logger();
        ASSERT_EQ(_rpc.AddService(&_users, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(_rpc.AddService(&_ai, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        brpc::ServerOptions options;
        options.num_threads = 4;
        ASSERT_EQ(_rpc.Start("127.0.0.1:0", &options), 0);
        _address = "127.0.0.1:" + std::to_string(_rpc.listen_address().port);
        //2.手工登记测试地址，避免访问真实服务。
        _channels = std::make_shared<biterpc::SvcChannels>();
        for (const char* name : {"auth", "models"}) {
            _channels->setWatch(name);
            _channels->addNode(name, _address);
        }
        auto callback = [](std::string, std::string) {};
        const std::shared_ptr<bitesvc::SvcWatcher> watcher =
            std::make_shared<bitesvc::SvcWatcher>("http://127.0.0.1:1", callback, callback);
        //3.装配真实网关路由并启动 HTTP 客户端。
        _impl = std::make_unique<GatewayServiceImpl>(_channels, watcher, "auth", "file", "database", "models");
        _impl->bindRoutes(_http);
        _http.new_task_queue = [] { return new httplib::ThreadPool(2); };
        const int port = _http.bind_to_any_port("127.0.0.1");
        ASSERT_GT(port, 0);
        _thread = std::thread([this] { _http.listen_after_bind(); });
        _http.wait_until_ready();
        _client = std::make_unique<httplib::Client>("127.0.0.1", port);
        _client->set_read_timeout(10, 0);
        _body["sessionId"] = "session";
        _body["userId"] = "forged";
    }

    /** @brief 等待 HTTP 请求退出后再关闭 RPC，避免回调访问已释放的测试服务。 */
    void TearDown() override {
        //1.停止接收 HTTP 请求并等待监听线程退出。
        _http.stop();
        if (_thread.joinable()) {
            _thread.join();
        }
        //2.等待已进入测试服务的回调结束。
        _rpc.Stop(0);
        _rpc.Join();
    }

    /** @brief 发送当前请求并核对公共响应字段，错误响应不应包含部分结果。 */
    Json::Value send(const std::string& route, const std::string& id, int status = 200, int code = 0) {
        //1.使用脚手架编码请求并访问真实路由。
        _body["requestId"] = id;
        std::string body;
        EXPECT_TRUE(bitejson::serialize(_body, &body));
        const httplib::Result result = _client->Post("/api/ai/" + route, body, "application/json");
        //2.检查返回状态和请求 ID，保留业务字段供各用例检查。
        EXPECT_TRUE(result);
        Json::Value json;
        if (result) {
            EXPECT_EQ(result->status, status);
            std::string error;
            EXPECT_TRUE(bitejson::unserialize(result->body, &json, &error));
            EXPECT_EQ(json["requestId"].asString(), id);
            EXPECT_EQ(json["errorCode"].asInt(), code);
            if (code != 0) {
                EXPECT_FALSE(json.isMember("result"));
            }
        }
        return json;
    }

    TestUserService _users;  // 用户鉴权测试服务。
    TestAIService _ai;  // 模型及聊天会话测试服务。
    brpc::Server _rpc;  // 两个 RPC 共用本机随机端口。
    std::string _address;  // 供注销测试节点使用。
    std::shared_ptr<biterpc::SvcChannels> _channels;  // 维护本机测试节点。
    std::unique_ptr<GatewayServiceImpl> _impl;  // HTTP 回调引用的接口实例。
    httplib::Server _http;  // 真实网关 HTTP 路由。
    std::thread _thread;  // 监听线程。
    std::unique_ptr<httplib::Client> _client;  // 通过回环地址请求网关。
    Json::Value _body{Json::objectValue};  // 当前用例的 POST 参数。
};

// 验证模型名称和描述，旧请求默认创建 Excel 会话，数据库请求透传原始连接串。
TEST_F(GatewayAITest, ModelsAndCreation) {
    //1.检查模型列表及空数组。
    const Json::Value models = send("models", "list")["result"]["modelList"];
    ASSERT_EQ(models.size(), 1U);
    EXPECT_EQ(models[0]["modelName"], "local");
    EXPECT_EQ(models[0]["modelDesc"], "本地模型");
    EXPECT_EQ(send("models", "empty")["result"]["modelList"], Json::Value(Json::arrayValue));

    //2.两种创建请求都必须使用鉴权得到的用户 ID。
    _body["modelName"] = "local";
    const Json::Value session = send("session/create", "excel")["result"];
    EXPECT_EQ(session["chatSessionId"], "chat");
    EXPECT_EQ(session["modelName"], "local");
    _body["sessionType"] = "database";
    _body["dbConnectionInfo"] = R"({"fileId":"db"})";
    EXPECT_EQ(send("session/create", "database")["result"]["chatSessionId"], "chat");
}

// 摘要不返回连接信息，打开本人历史时保留重连信息、消息内容及 64 位时间戳。
TEST_F(GatewayAITest, ListHistoryAndDelete) {
    //1.验证会话列表及空列表的 JSON 数组格式。
    const Json::Value sessions = send("chatSessionLists", "list")["result"]["chatSessionLists"];
    ASSERT_EQ(sessions.size(), 1U);
    EXPECT_EQ(sessions[0]["chatSessionId"], "chat");
    EXPECT_EQ(sessions[0]["modelName"], "local");
    EXPECT_EQ(sessions[0]["title"], "统计");
    EXPECT_EQ(sessions[0]["messageCount"], 2);
    EXPECT_EQ(sessions[0]["firstUserMessageContent"], "有几行");
    EXPECT_EQ(sessions[0]["createdAt"].asInt64(), 4000000000LL);
    EXPECT_EQ(sessions[0]["updatedAt"].asInt64(), 4000000001LL);
    EXPECT_EQ(sessions[0]["sessionType"], "database");
    EXPECT_FALSE(sessions[0].isMember("dbConnectionInfo"));
    EXPECT_EQ(send("chatSessionLists", "empty")["result"]["chatSessionLists"], Json::Value(Json::arrayValue));

    //2.检查恢复数据库和 Excel 两种页面所需的信息。
    _body["chatSessionId"] = "chat";
    const Json::Value history = send("history", "database")["result"];
    EXPECT_EQ(history["dbConnectionInfo"], R"({"fileId":"db"})");
    const Json::Value& message = history["messageList"][0];
    EXPECT_EQ(message["id"], "first");
    EXPECT_EQ(message["role"], "user");
    EXPECT_EQ(message["content"], "有几行");
    EXPECT_EQ(message["timestamp"].asInt64(), 4000000000LL);
    const Json::Value empty = send("history", "empty")["result"];
    EXPECT_EQ(empty["fileId"], "sheet");
    EXPECT_EQ(empty["messageList"], Json::Value(Json::arrayValue));

    //3.删除成功没有结果对象，业务拒绝保留原始错误。
    EXPECT_FALSE(send("delete", "remove").isMember("result"));
    const int denied = static_cast<int>(chat2Data::ErrorCode::AI_ACCESS_DENIED);
    EXPECT_EQ(send("delete", "denied", 200, denied)["errorMsg"], "无权删除");
}

// 六条路由先检查请求结构和登录态，错误请求都不能到达 AI。
TEST_F(GatewayAITest, ValidationAndAuthentication) {
    //1.非法字段在鉴权前返回 400。
    _body["modelName"] = "local";
    _body["dbConnectionInfo"] = Json::Value(Json::objectValue);
    send("session/create", "bad", 400, 400);
    send("history", "bad", 400, 400);
    send("delete", "bad", 400, 400);
    EXPECT_EQ(_users._calls.load(), 0);

    //2.登录失效时模型、会话及历史都不可访问。
    _body.removeMember("dbConnectionInfo");
    _body["sessionId"] = "expired";
    _body["chatSessionId"] = "chat";
    for (const char* route : {"models", "session/create", "chatSessionLists", "history", "delete"}) {
        send(route, "expired", 401, static_cast<int>(chat2Data::ErrorCode::USER_SESSION_INVALID));
    }
    EXPECT_EQ(_users._calls.load(), 5);
    EXPECT_EQ(_ai._calls.load(), 0);

    //3.流式路由也必须在开流之前拒绝缺字段、未登录和错误的枚举类型。
    send("sendStreamMessage", "missing", 400, 400);
    _body["chatType"] = "plain";
    _body["message"] = "问题";
    send("sendStreamMessage", "expired", 401, static_cast<int>(chat2Data::ErrorCode::USER_SESSION_INVALID));
    _body["dbType"] = "unknown";
    send("sendStreamMessage", "invalid", 400, 400);
    EXPECT_EQ(_ai._calls.load(), 0);
}

// 普通消息的第一条事件应在服务端结束前到达，所有内容按原始字节流转发。
TEST_F(GatewayAITest, StreamsBeforeUpstreamFinishes) {
    //1.捕获客户端实际收到的增量，第一条事件完整时通知上游继续发送。
    _body["chatSessionId"] = "chat";
    _body["chatType"] = "plain";
    _body["message"] = "统计\n人数";
    _body["requestId"] = "plain";
    httplib::Request request;
    request.method = "POST";
    request.path = "/api/ai/sendStreamMessage";
    request.set_header("Content-Type", "application/json");
    ASSERT_TRUE(bitejson::serialize(_body, &request.body));
    std::string body;
    bool received = false;  // true 表示已经通知测试服务继续推送。
    request.content_receiver = [&](const char* data, std::size_t size, std::size_t, std::size_t) {
        body.append(data, size);
        if (!received && body.find("\n\n") != std::string::npos) {
            received = true;
            _ai._received.set_value();
        }
        return true;
    };

    //2.核对多行空格、拆分标签和唯一结束标记，确保既不丢失也不重复包装。
    const httplib::Result result = _client->send(request);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->status, 200);
    EXPECT_EQ(result->get_header_value("Content-Type"), "text/event-stream");
    EXPECT_EQ(result->get_header_value("Cache-Control"), "no-cache");
    EXPECT_EQ(result->get_header_value("Transfer-Encoding"), "chunked");
    EXPECT_EQ(body, "data: 第一行\ndata:  第二行\n\ndata: <SQL_START>查询<SQL_END>\n\ndata: [DONE]\n\n");
    EXPECT_EQ(_ai._calls.load(), 1);
}

// 文件场景和数据库场景均使用当前登录用户。旧版网页缺少 dbType 时根据已绑定的文件恢复类型。
TEST_F(GatewayAITest, StreamsExcelAndDatabases) {
    //1.先发 Excel 请求，再发送字符串、枚举和旧版三种数据库请求。
    _body["chatSessionId"] = "chat";
    _body["message"] = "统计\n人数";
    for (const std::string& id : std::vector<std::string>{"sheet", "mysql", "sqlite", "legacy"}) {
        _body["requestId"] = id;
        if (id == "sheet") {
            _body["chatType"] = "excel";
            _body["fileId"] = "report";
        } else {
            _body.removeMember("fileId");
            _body["chatType"] = "database";
            _body["dbConnectId"] = "connection";
            _body["tableName"] = "people,orders";
            if (id == "mysql") {
                _body["dbType"] = "MySQL";
            } else if (id == "sqlite") {
                _body["dbType"] = 2;
            } else {
                _body.removeMember("dbType");
                _body["databaseName"] = "db";
            }
        }

        //2.每次都应成功结束，仅旧版请求额外查询一次会话。
        std::string body;
        ASSERT_TRUE(bitejson::serialize(_body, &body));
        const httplib::Result result = _client->Post("/api/ai/sendStreamMessage", body, "application/json");
        ASSERT_TRUE(result);
        EXPECT_NE(result->body.find("data: [DONE]"), std::string::npos) << result->body;
    }
    EXPECT_EQ(_ai._calls.load(), 5);
    EXPECT_EQ(_users._calls.load(), 4);
}

// AI 开流前拒绝时网关转成错误事件，流内错误直接透传，节点下线时也不能伪造 [DONE]。
TEST_F(GatewayAITest, StreamFailures) {
    //1.使用已鉴权的普通会话，分别模拟拒绝、模型中断和节点下线。
    _body["chatSessionId"] = "chat";
    _body["chatType"] = "plain";
    _body["message"] = "统计\n人数";
    for (const std::string& id : std::vector<std::string>{"denied", "failed", "offline"}) {
        if (id == "offline") {
            _channels->delNode("models", _address);
        }
        _body["requestId"] = id;
        std::string body;
        ASSERT_TRUE(bitejson::serialize(_body, &body));
        const httplib::Result result = _client->Post("/api/ai/sendStreamMessage", body, "application/json");

        //2.解析单个错误事件。错误中不应混入原始 RPC 响应、额外的 data 前缀或成功标记。
        ASSERT_TRUE(result);
        ASSERT_EQ(result->status, 200);
        EXPECT_EQ(result->body.find("data: "), 0U);
        EXPECT_EQ(result->body.find("[DONE]"), std::string::npos);
        Json::Value event;
        std::string error;
        ASSERT_TRUE(bitejson::unserialize(result->body.substr(6), &event, &error)) << result->body;
        EXPECT_EQ(event["error"], id == "denied" ? "无权访问" : (id == "failed" ? "模型中断" : "AI 服务不可用"));
    }
    EXPECT_EQ(_ai._calls.load(), 2);
}

// 上游只写半条事件就断开时，客户端仍能单独读出网关的错误事件。
TEST_F(GatewayAITest, InterruptedStream) {
    //1.用本地 HTTP 节点模拟中断。返回 false 会提前断开连接，跳过分块传输的结束块。
    _body["requestId"] = "interrupted";
    _body["chatSessionId"] = "chat";
    _body["chatType"] = "plain";
    _body["message"] = "你好";
    std::string body;
    ASSERT_TRUE(bitejson::serialize(_body, &body));
    httplib::Server backend;
    backend.Post("/chat2Data.AiService.AIService/SendMessage", [](const httplib::Request&, httplib::Response& reply) {
        reply.set_chunked_content_provider("text/event-stream", [](std::size_t, httplib::DataSink& sink) {
            const std::string partial = "data: 未完成";
            sink.write(partial.data(), partial.size());
            return false;
        });
    });
    const int port = backend.bind_to_any_port("127.0.0.1");
    ASSERT_GT(port, 0);
    _channels->delNode("models", _address);
    _channels->addNode("models", "127.0.0.1:" + std::to_string(port));

    //2.通过网关发送请求，先关闭测试节点再验证错误，避免断言失败时留下运行中的线程。
    std::thread thread([&backend] { backend.listen_after_bind(); });
    backend.wait_until_ready();
    const httplib::Result result = _client->Post("/api/ai/sendStreamMessage", body, "application/json");
    backend.stop();
    thread.join();
    ASSERT_TRUE(result);
    EXPECT_EQ(result->body.find("data: 未完成\n\ndata: {\"error\":"), 0U) << result->body;
    EXPECT_EQ(result->body.find("[DONE]"), std::string::npos);
}

// 后端缺少关键结果返回 500，通信中断或节点下线返回 503。
TEST_F(GatewayAITest, BackendFailures) {
    //1.模拟缺少会话对象及历史结果，不能误报成功。
    _body["modelName"] = "local";
    _body["chatSessionId"] = "chat";
    send("session/create", "missing", 500, 500);
    send("history", "missing", 500, 500);

    //2.先模拟 RPC 故障，再移除唯一节点，核对没有自动重试。
    send("models", "offline", 503, 503);
    _channels->delNode("models", _address);
    send("delete", "gone", 503, 503);
    EXPECT_EQ(_ai._calls.load(), 3);
}

}  // namespace
}  // namespace GatewayService
