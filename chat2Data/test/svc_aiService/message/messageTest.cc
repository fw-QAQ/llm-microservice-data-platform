#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <ChatSDK.h>
#include <bite_scaffold/json_util.h>
#include <bite_scaffold/log.h>
#include <bite_scaffold/rpc.h>
#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>
#include <httplib.h>
#include <odb/connection.hxx>

#include "aiBusiness.h"
#include "aimessageHandler.h"
#include "aiServiceImpl.h"
#include "chatSessionData.h"
#include "chatSessionMgr.h"
#include "databaseFactory.h"
#include "dbBusiness.h"
#include "dbService.pb.h"
#include "dbServiceImpl.h"
#include "fileService.pb.h"
#include "notifyService.pb.h"
#include "promptTemplate.h"
#include "testSupport.h"
#include "userService.pb.h"

namespace aiService {
namespace {

namespace rpc = chat2Data::AiService;
namespace db = chat2Data::DatabaseService;
namespace file = chat2Data::fileService;
namespace user = chat2Data::userService;
namespace notify = chat2Data::notifyService;
using chat2Data::ErrorCode;
using fileService::test::expectError;

// 同名变量全部替换，后续替换不会修改用户输入或破坏模板中的 JSON。
TEST(PromptTemplateTest, OnlyReplacesTemplateVariables) {
    //1.输入本身含有另一个变量名，模板还包含普通大括号。
    PromptTemplate prompt(R"({type} {type} {"示例":"{input}"} {empty})");
    prompt.setVariable("input", "{type}\n中文");
    prompt.setVariable("type", "SQLite");
    prompt.setVariable("empty", "");

    //2.确认只替换模板原有的位置。
    EXPECT_EQ(prompt.getPrompt(), "SQLite SQLite {\"示例\":\"{type}\n中文\"} ");
}

// 重复设置变量后，所有同名占位符使用最新值，已经生成的提示词保持不变。
TEST(PromptTemplateTest, UsesLatestValueOnEachRender) {
    //1.首次生成时只填写数据库类型。
    PromptTemplate prompt("{type}{type} {table_name}");
    prompt.setVariable("type", "MySQL");
    const std::string first = prompt.getPrompt();

    //2.更新变量并补齐表名，核对两次生成的结果。
    prompt.setVariable("type", "SQLite");
    prompt.setVariable("table_name", "people");
    EXPECT_EQ(prompt.getPrompt(), "SQLiteSQLite people");
    EXPECT_EQ(first, "MySQLMySQL {table_name}");
}

// 嵌套 JSON 中只替换已知变量，未配对的大括号和未知变量都按原文保留。
TEST(PromptTemplateTest, PreservesNestedJsonAndUnmatchedBraces) {
    //1.模板包含 JSON 示例和未写完的占位符。
    PromptTemplate prompt(R"({"data":{"value":"{input}","other":"{unknown}"}} {tail)");
    prompt.setVariable("input", "中文");

    //2.检查外层 JSON 和尾部文本都没有被截断。
    EXPECT_EQ(prompt.getPrompt(), R"({"data":{"value":"中文","other":"{unknown}"}} {tail)");
}

// 使用本机 HTTP 返回 Ollama 的逐行 JSON，真实 SDK 负责拆分增量和判断结束标记。
class ModelServer {
public:
    /** @brief 随机选择回环端口，根据最后一条输入返回可重复的模型结果，监听失败让用例失败。 */
    void start() {
        //1.识别内部提示词和普通文本，检查输入是否带有当前阶段需要的数据。
        _server.Post("/api/chat", [this](const httplib::Request& request, httplib::Response& response) {
            Json::Value body;
            std::string error;
            ASSERT_TRUE(bitejson::unserialize(request.body, &body, &error));
            const Json::Value& history = body["messages"];
            ASSERT_FALSE(history.empty());
            const std::string input = history[history.size() - 1]["content"].asString();
            std::vector<std::string> chunks;
            if (input.find("邮件参数:") != std::string::npos) {
                EXPECT_NE(input.find("实际人数"), std::string::npos);
                EXPECT_NE(input.find("统计记录"), std::string::npos);
                EXPECT_NE(input.find("共六人"), std::string::npos);
                chunks = {R"({"subject":"人数","content":"<p>六人</p>"})"};
            } else if (input.find("本次分析的任务列表") != std::string::npos) {
                EXPECT_NE(input.find("1. 计数"), std::string::npos);
                EXPECT_EQ(input.find("{sql_result}"), std::string::npos);
                chunks = {R"({"summary":"共六人",)", R"("chartType":"Table","data":{"rows":[["错误值"]]}})"};
                if (input.find("错误总结") != std::string::npos) {
                    chunks = {"invalid"};
                }
            } else if (input.find("当前后端连接的数据库类型") != std::string::npos) {
                EXPECT_NE(input.find("sample5"), std::string::npos);
                EXPECT_EQ(input.find("sample6"), std::string::npos);
                EXPECT_EQ(input.find("{table_schema}"), std::string::npos);
                EXPECT_EQ(input.find("{display_type}"), std::string::npos);
                if (input.find("请寄给本人") != std::string::npos) {
                    chunks = {"好的，我将发送邮件。<EMA", "IL_START> sendEmail <EMAIL_END>"};
                } else if (input.find("寄给本人") != std::string::npos) {
                    chunks = {"<EMA", "IL_START>sendEmail<EMAIL_END>"};
                } else {
                    std::string sql = "-- 统计\nSELECT COUNT(*) AS total FROM people;";
                    if (input.find("访问其他表") != std::string::npos) {
                        sql = "SELECT * FROM other;";
                    } else if (input.find("多条语句") != std::string::npos) {
                        sql += "SELECT * FROM people;";
                    }
                    // 刻意让 SQL 开始标签跨越两个网络增量。
                    chunks = {"<TITLE_START>实际人数<TITLE_END><TASKS_START>1. 计数<TASKS_END>",
                              "<ANALYSIS_START>统计记录<ANALYSIS_END><SQ", "L_START>" + sql + "<SQL_END>"};
                }
            } else {
                if (_duringChat) {
                    _duringChat();
                }
                chunks = {"第一行\n 第二行", "结束"};
            }

            //2.最后一块才设置 done，模拟断流时省略完成标记。
            Json::StreamWriterBuilder writer;
            writer["indentation"] = "";
            std::string result;
            for (std::size_t i = 0; i < chunks.size(); ++i) {
                Json::Value part;
                part["message"]["content"] = chunks[i];
                part["done"] = i + 1 == chunks.size() && input != "模拟断流";
                result += Json::writeString(writer, part) + "\n";
            }
            response.set_content(result, "application/x-ndjson");
        });

        //3.等监听线程就绪后再初始化 SDK，测试过程不访问外部模型。
        const int port = _server.bind_to_any_port("127.0.0.1");
        ASSERT_GT(port, 0);
        _listener = std::thread([this] { _server.listen_after_bind(); });
        _server.wait_until_ready();
        _model = std::make_shared<ai_chat_sdk::OllamaConfig>();
        _model->model_name = "local";
        _model->model_desc = "回环模型";
        _model->endpoint = "http://127.0.0.1:" + std::to_string(port);
    }

    /** @brief 断言提前返回时也先停止监听，再回收线程。 */
    ~ModelServer() {
        _server.stop();
        if (_listener.joinable()) {
            _listener.join();
        }
    }

    std::function<void()> _duringChat;  // 在模型回复前触发同一会话的并发操作。
    std::shared_ptr<ai_chat_sdk::OllamaConfig> _model;  // 指向本用例 HTTP 服务的 SDK 配置。

private:
    httplib::Server _server;  // 模拟 Ollama 的 HTTP 服务。
    std::thread _listener;  // 监听回环请求的线程。
};

// 本机身份服务同时提供数据库登录校验和收件地址。
class TestUser : public user::UserService {
public:
    /** @brief 只有测试登录会话能访问内存数据库。 */
    void IsSessionValid(google::protobuf::RpcController*, const user::IsSessionValidRequest* request,
                        user::IsSessionValidResponse* response, google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        response->set_request_id(request->request_id());
        response->set_is_valid(request->session_id() == "login");
        response->set_user_id("owner");
    }

    /** @brief 验证通知收件人的身份信息并返回测试地址。 */
    void GetUserInfo(google::protobuf::RpcController*, const user::GetUserInfoRequest* request,
                     user::GetUserInfoResponse* response, google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        EXPECT_EQ(request->session_id(), "login");
        EXPECT_EQ(request->user_id(), "owner");
        response->mutable_result()->mutable_user_info()->set_email("owner@example.invalid");
    }
};

// 只检查通知服务收到的字段，不向任何邮箱发送邮件。
class TestNotify : public notify::NotifyService {
public:
    /** @brief 检查收件人、主题和 HTML，并记录投递请求次数。 */
    void SendEmail(google::protobuf::RpcController*, const notify::SendEmailRequest* request,
                   notify::SendEmailResponse* response, google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        EXPECT_EQ(request->to_email(), "owner@example.invalid");
        EXPECT_EQ(request->subject(), "人数");
        EXPECT_EQ(request->content(), "<p>六人</p>");
        ++_calls;
        if (request->request_id() == "full") {
            response->set_error_code(static_cast<int>(ErrorCode::NOTIFY_QUEUE_FULL));
        }
    }

    std::atomic<int> _calls{0};  // 实际调用次数，确认失败后没有自动重发。
};

// Excel 文件只映射到本用例的人员表。
class TestFile : public file::FileService {
public:
    /** @brief 确认使用登录会话和已绑定文件获取表名。 */
    void GetWorksheetDBTables(google::protobuf::RpcController*, const file::GetWorksheetDBTablesRequest* request,
                              file::GetWorksheetDBTablesResponse* response, google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        EXPECT_EQ(request->session_id(), "login");
        EXPECT_EQ(request->file_id(), "sheet");
        response->mutable_result()->add_worksheet_dbtables("people");
    }
};

// 无外部依赖。用真实 DBServiceImpl 和内存 SQLite 执行 SQL，文件、用户、通知只在回环上提供测试响应。
class MessageTest : public testing::Test {
protected:
    /** @brief 创建独立 SDK 会话、工作表和普通数据库连接，启动失败时由 TearDown 回收已启动的资源。 */
    void SetUp() override {
        //1.使用本地模型和独立内存消息库。
        if (!bitelog::g_logger) {
            bitelog::bitelog_init();
        }
        ASSERT_NO_FATAL_FAILURE(_model.start());
        _sdk = std::make_shared<ai_chat_sdk::ChatSDK>(":memory:");
        ASSERT_TRUE(_sdk->initModels({_model._model}));
        _request.set_chat_session_id(_sdk->createSession("local"));
        _request.set_user_id("owner");
        _request.set_session_id("login");
        _request.set_chat_type("database");
        _request.set_db_type(rpc::SQLITE);
        _request.set_table_name(" people, people ");
        _request.set_message("统计人数");

        //2.两条连接各建一张六行的表，第六行用于确认分析提示词只包含前五行。
        _channels = std::make_shared<biterpc::SvcChannels>();
        std::shared_ptr<databaseService::DBConnMgr> connections = std::make_shared<databaseService::DBConnMgr>();
        for (bool excel : {true, false}) {
            databaseService::SQLiteConfig config;
            config._filePath = ":memory:";
            std::unique_ptr<databaseService::IDatabase> database =
                databaseService::DatabaseFactory::getInstance().createDatabase(databaseService::DBType::SQLITE, config);
            database->connect();
            database->executeUpdate("CREATE TABLE people(name TEXT);");
            database->executeUpdate("INSERT INTO people VALUES ('a'),('b'),('c'),('d'),('sample5'),('sample6');");
            const std::string id = connections->createConnection("owner", databaseService::DBType::SQLITE,
                                                                  std::move(database), excel);
            if (!excel) {
                _request.set_db_connect_id(id);
            }
        }

        //3.将同一回环地址登记到四个测试服务，使用与正式服务相同的信道选择接口。
        std::shared_ptr<databaseService::DBBusiness> business = std::make_shared<databaseService::DBBusiness>(
            connections, _channels, databaseService::MySQLConfig());
        _database = std::make_unique<databaseService::DBServiceImpl>(business);
        ASSERT_EQ(_server.AddService(_database.get(), brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(_server.AddService(&_user, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(_server.AddService(&_file, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(_server.AddService(&_notify, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        brpc::ServerOptions options;
        options.has_builtin_services = false;
        ASSERT_EQ(_server.Start("127.0.0.1:0", &options), 0);
        const std::string address = "127.0.0.1:" + std::to_string(_server.listen_address().port);
        for (const std::string service : {"DataBaseService", "FileService", "userService", "NotifyService"}) {
            _channels->setWatch(service);
            _channels->addNode(service, address);
        }
    }

    /** @brief 停止测试 RPC 后再释放服务对象及内存数据库。 */
    void TearDown() override {
        _server.Stop(0);
        _server.Join();
    }

    /** @brief 同步发送当前请求，累积本轮可展示内容。处理失败时保留已发送的片段并向用例抛出异常。 */
    void send() {
        _output.clear();
        AIMessageHandler handler(_sdk, _channels);
        handler.sendMessage(_request, [this](const std::string& chunk) { _output += chunk; });
    }

    ModelServer _model;  // 回环模型服务。
    std::shared_ptr<ai_chat_sdk::ChatSDK> _sdk;  // 用例独占的 SDK。
    rpc::SendMessageRequest _request;  // 当前要发送的消息。
    std::string _output;  // 按回调顺序拼接的正文。
    std::shared_ptr<biterpc::SvcChannels> _channels;  // 测试节点集合。
    std::unique_ptr<databaseService::DBServiceImpl> _database;  // 实际的数据库 RPC 服务。
    TestUser _user;  // 测试身份校验。
    TestFile _file;  // 测试工作表映射。
    TestNotify _notify;  // 本地邮件接收器。
    brpc::Server _server;  // 监听测试 RPC 的服务器。
};

// 真实 SQLite 执行后的计数覆盖模型构造的数据，历史只有原始问题、分析和最终图表。
TEST_F(MessageTest, DatabaseAnalysisAndRepeatEmail) {
    //1.跨片段的 SQL 标签和正文完整推送给前端，历史分析仍不含 SQL。
    send();
    EXPECT_NE(_output.find("<SQL_START>-- 统计\nSELECT COUNT(*) AS total FROM people;<SQL_END>"), std::string::npos);
    const std::shared_ptr<ai_chat_sdk::Session> session = _sdk->getSession(_request.chat_session_id());
    ASSERT_EQ(session->messages.size(), 3U);
    EXPECT_EQ(session->messages[0].content, "统计人数");
    EXPECT_NE(session->messages[1].content.find("统计记录"), std::string::npos);
    EXPECT_EQ(session->messages[1].content, _output.substr(0, _output.find("<SQL_START>")));
    const std::string& chart = session->messages[2].content;
    EXPECT_NE(chart.find(R"("rows":[["6"]])"), std::string::npos);
    EXPECT_NE(chart.find(R"("chartType":"Table")"), std::string::npos);
    EXPECT_NE(chart.find("<CHART_DATA>"), std::string::npos);
    EXPECT_EQ(chart.find("错误值"), std::string::npos);

    //2.带说明文字和仅含指令的回复都应触发邮件发送，工具指令不推送给前端。
    _request.set_message("请寄给本人");
    send();
    EXPECT_EQ(_output, "好的，我将发送邮件。<EMAIL_START>邮件发送成功，请注意查收<EMAIL_END>");
    _request.set_message("寄给本人");
    send();
    EXPECT_EQ(_notify._calls.load(), 2);
    EXPECT_EQ(_output, "<EMAIL_START>邮件发送成功，请注意查收<EMAIL_END>");
    ASSERT_EQ(session->messages.size(), 7U);
    EXPECT_EQ(session->messages.back().content, _output);

    //3.通知服务拒绝入队时传回明确错误，不重复投递。
    _request.set_request_id("full");
    expectError([&] { send(); }, ErrorCode::NOTIFY_QUEUE_FULL);
    EXPECT_NE(_output.find("<EMAIL_START>邮件发送失败"), std::string::npos);
    EXPECT_EQ(_notify._calls.load(), 3);
}

// Excel 路径从文件服务获取表名，使用默认连接，也能完成两阶段分析。
TEST_F(MessageTest, ExcelAnalysis) {
    //1.清除普通数据库的连接和表名，确保来自工作表映射。
    _request.set_chat_type("excel");
    _request.set_file_id("sheet");
    _request.set_db_type(rpc::EXCEL);
    _request.clear_table_name();
    _request.clear_db_connect_id();

    //2.检查分析内容和真实查询结果。
    send();
    EXPECT_NE(_output.find("实际人数"), std::string::npos);
    EXPECT_NE(_output.find(R"("rows":[["6"]])"), std::string::npos);
}

// 没有历史、越权表、多个 SQL 或错误总结均不能写入内部提示词或未完成的分析。
TEST_F(MessageTest, RejectsInvalidAnalysis) {
    //1.没有可用分析时不生成邮件。
    _request.set_message("寄给本人");
    expectError([&] { send(); }, ErrorCode::AI_EMAIL_HISTORY_ERROR);
    EXPECT_EQ(_notify._calls.load(), 0);

    //2.分别检查表范围、校验器和总结解析错误。
    _request.set_message("访问其他表");
    expectError([&] { send(); }, ErrorCode::DB_ACCESS_DENIED);
    _request.set_message("多条语句");
    expectError([&] { send(); }, ErrorCode::DB_INVALID_SQL);
    _request.set_message("错误总结");
    expectError([&] { send(); }, ErrorCode::AI_SUMMARY_ERROR);
    EXPECT_TRUE(_sdk->getSession(_request.chat_session_id())->messages.empty());
}

// 使用已有独立 MySQL 和 Redis 测试环境，缺少 CHAT2DATA_MYSQL_PASSWORD 或
// CHAT2DATA_REDIS_PASSWORD 时由 DataTest 跳过。模型和 AI 服务均通过本机 HTTP 访问。
class StreamTest : public fileService::test::DataTest {
protected:
    /** @brief 复用独立数据库，启动测试模型与真实 AI 接口。后端不可用时沿用基类跳过条件。 */
    void SetUp() override {
        //1.准备测试库和 SDK。回环模型在生成回复期间尝试删除当前会话，应当被拒绝。
        DataTest::SetUp();
        if (IsSkipped() || HasFatalFailure()) {
            return;
        }
        _model._duringChat = [this] {
            expectError([this] { _businessAI->deleteSession(_userId, _id); }, ErrorCode::AI_SESSION_BUSY);
        };
        ASSERT_NO_FATAL_FAILURE(_model.start());
        std::shared_ptr<ai_chat_sdk::ChatSDK> sdk = std::make_shared<ai_chat_sdk::ChatSDK>(
            _directory + "/chat.db", ai_chat_sdk::SessionIdFormat::COMPACT);
        ASSERT_TRUE(sdk->initModels({_model._model}));

        //2.注册实际 AI 服务，让 HTTP 客户端读取 brpc 推送的内容。
        std::shared_ptr<ChatSessionData> data = std::make_shared<ChatSessionData>(_database, _redis);
        std::shared_ptr<ChatSessionMgr> sessions = std::make_shared<ChatSessionMgr>(data, _fileData);
        _businessAI = std::make_shared<AIBusiness>(sdk, sessions, _channels);
        std::unique_ptr<AIServiceImpl> service = std::make_unique<AIServiceImpl>(_businessAI);
        _server = biterpc::RpcServerFactory::create(0, service.release());
        ASSERT_TRUE(_server);
    }

    /** @brief 无论用例在哪一步返回，先停止 RPC，再释放模型、SQLite 和测试库。 */
    void TearDown() override {
        if (_server) {
            _server->Stop(0);
            _server->Join();
            _server.reset();
        }
        if (_businessAI && !_id.empty()) {
            EXPECT_NO_THROW(_businessAI->deleteSession(_userId, _id));
        }
        _businessAI.reset();
        DataTest::TearDown();
    }

    ModelServer _model;  // 提供可控增量的本机模型。
    std::shared_ptr<AIBusiness> _businessAI;  // 直接检查会话元数据及历史。
    std::shared_ptr<brpc::Server> _server;  // 提供真实 HTTP 流的 AI RPC 监听器。
    std::string _id;  // 当前用例创建的聊天会话 ID。
};

// 真实 HTTP 响应只返回 SSE，普通对话自动保存两条，模型意外断流时没有成功结束标记。
TEST_F(StreamTest, PlainAndInterruptedStream) {
    //1.使用真实会话存储和回环模型建立聊天会话。
    _id = _businessAI->createSession(_userId, "local", "excel", "")._chatSessionId;

    //2.用协议字段请求 brpc HTTP 入口，确认换行、空格和结束标记。
    httplib::Client client("127.0.0.1", _server->listen_address().port);
    client.set_read_timeout(5);
    Json::Value request;
    request["request_id"] = "test";
    request["session_id"] = "login";
    request["user_id"] = _userId;
    request["chat_session_id"] = _id;
    request["chat_type"] = "plain";
    request["message"] = "普通聊天";
    const std::string path = "/chat2Data.AiService.AIService/SendMessage";
    const httplib::Result answer = client.Post(path, request.toStyledString(), "application/json");
    ASSERT_TRUE(answer) << httplib::to_string(answer.error());
    ASSERT_EQ(answer->status, 200) << answer->body;
    EXPECT_EQ(answer->get_header_value("Content-Type"), "text/event-stream");
    EXPECT_EQ(answer->body, "data: 第一行\ndata:  第二行\n\ndata: 结束\n\ndata: [DONE]\n\n");
    const ChatSessionHistory history = _businessAI->getSessionHistory(_userId, _id);
    ASSERT_EQ(history._messages.size(), 2U);
    EXPECT_EQ(history._session._messageCount, 2);
    EXPECT_EQ(history._session._title, "普通聊天");

    //3.模型未发完成标记时，AI 服务应关闭流并报告错误。
    request["message"] = "模拟断流";
    const httplib::Result failure = client.Post(path, request.toStyledString(), "application/json");
    ASSERT_TRUE(failure);
    EXPECT_NE(failure->body.find("data: {\"error\":"), std::string::npos);
    EXPECT_EQ(failure->body.find("[DONE]"), std::string::npos);
}

// 通过 HTTP 访问 MySQL 会话，核对最终图表与历史记录都使用真实查询结果。
TEST_F(StreamTest, MySQLAnalysisAndHistory) {
    //1.只在本进程创建的独立测试库中准备六行。最后一行不参与提示词采样，但必须计入统计。
    ASSERT_NO_FATAL_FAILURE(startDependencies());
    _database->connection()->execute("CREATE TABLE people (name VARCHAR(50))");
    _database->connection()->execute("INSERT INTO people VALUES ('a'),('b'),('c'),('d'),('sample5'),('sample6')");

    //2.使用数据库服务正式入口取得当前用户的连接 ID。
    const std::shared_ptr<brpc::Channel> channel = _channels->getNode("DataBaseService");
    ASSERT_TRUE(channel);
    db::DatabaseService_Stub stub(channel.get());
    db::ConnectDatabaseRequest connect;
    connect.set_session_id("valid-session");
    connect.mutable_database()->set_type(db::DATABASE_TYPE_MYSQL);
    db::MySQLDatabaseConfig& mysql = *connect.mutable_database()->mutable_mysql_config();
    mysql.set_host(_mysqlConfig.host);
    mysql.set_port(_mysqlConfig.port);
    mysql.set_name(_mysqlConfig.db);
    mysql.set_username(_mysqlConfig.user);
    mysql.set_password(_mysqlConfig.passwd);
    db::ConnectDatabaseResponse response;
    brpc::Controller controller;
    stub.ConnectDatabase(&controller, &connect, &response, nullptr);
    ASSERT_FALSE(controller.Failed()) << controller.ErrorText();
    ASSERT_EQ(response.error_code(), 0) << response.error_msg();

    //3.会话只保存重连配置示例，不把测试库密码写入聊天记录。查询使用上一步建立的真实连接。
    const std::string config = R"({"host":"db","port":3306,"name":"data","username":"test","password":""})";
    _id = _businessAI->createSession(_userId, "local", "database", config)._chatSessionId;
    Json::Value request;
    request["request_id"] = "mysql";
    request["session_id"] = "valid-session";
    request["user_id"] = _userId;
    request["chat_session_id"] = _id;
    request["chat_type"] = "database";
    request["db_type"] = "MYSQL";
    request["db_connect_id"] = response.result().connection_id();
    request["table_name"] = "people";
    request["message"] = "统计人数";
    httplib::Client client("127.0.0.1", _server->listen_address().port);
    client.set_read_timeout(5);
    const httplib::Result answer = client.Post("/chat2Data.AiService.AIService/SendMessage",
                                               request.toStyledString(), "application/json");
    ASSERT_TRUE(answer) << httplib::to_string(answer.error());

    //4.结束标记只出现一次，紧接着读历史就能看到用户消息、分析和包含实际数据的图表。
    const std::string done = "data: [DONE]\n\n";
    ASSERT_NE(answer->body.find(done), std::string::npos) << answer->body;
    EXPECT_EQ(answer->body.find(done) + done.size(), answer->body.size());
    EXPECT_NE(answer->body.find("data: SELECT COUNT(*) AS total FROM people;<SQL_END>"), std::string::npos);
    const ChatSessionHistory history = _businessAI->getSessionHistory(_userId, _id);
    ASSERT_EQ(history._messages.size(), 3U);
    EXPECT_EQ(history._session._messageCount, 3);
    EXPECT_EQ(history._messages[0]._content, "统计人数");
    EXPECT_NE(history._messages[1]._content.find("统计记录"), std::string::npos);
    EXPECT_NE(history._messages[2]._content.find(R"("rows":[["6"]])"), std::string::npos);
    EXPECT_NE(answer->body.find(history._messages[2]._content), std::string::npos);
}

}  // namespace
}  // namespace aiService
