#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <bite_scaffold/etcd.h>
#include <bite_scaffold/json_util.h>
#include <bite_scaffold/log.h>
#include <bite_scaffold/rpc.h>
#include <bite_scaffold/util.h>
#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>
#include <httplib.h>
#include <spdlog/sinks/ostream_sink.h>

#include "errorHandler.h"
#include "gatewayServiceImpl.h"
#include "userService.pb.h"

namespace GatewayService {
namespace {

namespace rpc = chat2Data::userService;
using chat2Data::ErrorCode;

struct UserApi {
    const char* path;  // API.md 中的 HTTP 路径。
    const char* method;  // 对应的用户 RPC 方法名称。
    std::vector<std::pair<std::string, std::string>> fields;  // JSON 小驼峰字段与 Proto 字段名。
};

const std::vector<UserApi>& userApis() {
    static const std::vector<UserApi> APIS = {
        {"/api/user/valid/nickname", "ValidNickname", {{"nickname", "nickname"}}},
        {"/api/user/valid/email", "ValidEmail", {{"email", "email"}}},
        {"/api/user/register", "UserRegister", {{"nickname", "nickname"}, {"password", "password"},
                                              {"email", "email"}}},
        {"/api/user/passwd/login", "PasswdLogin", {{"username", "username"}, {"password", "password"}}},
        {"/api/user/code", "GetCode", {{"email", "email"}}},
        {"/api/user/vcode/login", "VcodeLogin", {{"email", "email"}, {"verifyCode", "verify_code"},
                                             {"codeId", "code_id"}}},
        {"/api/user/session/login", "SessionLogin", {{"sessionId", "session_id"}}},
        {"/api/user/logout", "Logout", {{"sessionId", "session_id"}}},
        {"/api/user/info", "GetUserInfo", {{"sessionId", "session_id"}, {"userId", "user_id"}}},
    };
    return APIS;
}

/** @brief 在真实 brpc 服务端记录协议请求，定向模拟传输、业务及无效响应，不访问 MySQL/Redis。 */
class RecordingUserService : public rpc::UserService {
public:
    enum class Behavior { SUCCESS, TRANSPORT_ERROR, BUSINESS_ERROR, INVALID_SESSION, EMPTY_RESULT,
                          WRONG_REQUEST_ID, EMPTY_USER_ID };
    struct Call {
        std::string method;  // 本次收到的 RPC 方法。
        std::string body;  // 原始 Proto 请求序列化数据，供测试逐字段核对。
    };

    void setBehavior(const std::string& method, Behavior behavior) {
        std::lock_guard<std::mutex> lock(_mutex);
        _method = method;
        _behavior = behavior;
    }

    std::vector<Call> calls() const {
        std::lock_guard<std::mutex> lock(_mutex);
        return _calls;
    }

    void CallMethod(const google::protobuf::MethodDescriptor* method, google::protobuf::RpcController* controller,
                    const google::protobuf::Message* request, google::protobuf::Message* response,
                    google::protobuf::Closure* done) override {
        brpc::ClosureGuard doneGuard(done);
        std::lock_guard<std::mutex> lock(_mutex);
        _calls.push_back({method->name(), request->SerializeAsString()});
        const auto behavior = method->name() == _method ? _behavior : Behavior::SUCCESS;
        if (behavior == Behavior::TRANSPORT_ERROR) {
            controller->SetFailed("simulated user RPC failure");
            return;
        }
        const auto* idField = request->GetDescriptor()->FindFieldByName("request_id");
        const auto requestId = request->GetReflection()->GetString(*request, idField);
        const auto* reflection = response->GetReflection();
        reflection->SetString(response, response->GetDescriptor()->FindFieldByName("request_id"),
                              behavior == Behavior::WRONG_REQUEST_ID ? "wrong-request" : requestId);
        if (behavior == Behavior::BUSINESS_ERROR) {
            reflection->SetInt32(response, response->GetDescriptor()->FindFieldByName("error_code"),
                                 static_cast<int>(ErrorCode::USER_REDIS_ERROR));
            reflection->SetString(response, response->GetDescriptor()->FindFieldByName("error_msg"), "Redis操作失败");
            return;
        }
        if (behavior == Behavior::EMPTY_RESULT) {
            return;
        }
        if (method->name() == "PasswdLogin") {
            static_cast<rpc::PasswdLoginResponse*>(response)->mutable_result()->set_session_id("password-session");
        } else if (method->name() == "GetCode") {
            static_cast<rpc::GetCodeResponse*>(response)->mutable_result()->set_code_id("email-code-id");
        } else if (method->name() == "VcodeLogin") {
            static_cast<rpc::VcodeLoginResponse*>(response)->mutable_result()->set_session_id("verify-session");
        } else if (method->name() == "IsSessionValid") {
            auto* valid = static_cast<rpc::IsSessionValidResponse*>(response);
            valid->set_is_valid(behavior != Behavior::INVALID_SESSION);
            if (valid->is_valid() && behavior != Behavior::EMPTY_USER_ID) {
                valid->set_user_id("owner-user");
            }
        } else if (method->name() == "GetUserInfo") {
            auto* user = static_cast<rpc::GetUserInfoResponse*>(response)->mutable_result()->mutable_user_info();
            user->set_user_id("owner-user");
            user->set_nickname("用户昵称");
            user->set_email("owner@example.com");
        }
    }

private:
    mutable std::mutex _mutex;  // 保护 HTTP 测试线程与 RPC 工作线程之间的行为配置和调用记录。
    std::vector<Call> _calls;  // 按到达顺序记录鉴权和业务请求。
    std::string _method;  // 指定需要模拟异常的 RPC 方法。
    Behavior _behavior = Behavior::SUCCESS;  // 指定方法的响应行为，其他方法正常返回。
};

class GatewayUserServiceTest : public testing::TestWithParam<UserApi> {
protected:
    void SetUp() override {
        bitelog::g_logger = std::make_shared<spdlog::logger>(
            "gatewayUserServiceTest", std::make_shared<spdlog::sinks::ostream_sink_mt>(_logs));
        bitelog::g_logger->set_level(spdlog::level::info);
        ASSERT_EQ(_rpcServer.AddService(&_userService, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        brpc::ServerOptions options;
        options.num_threads = 4;
        ASSERT_EQ(_rpcServer.Start("127.0.0.1:0", &options), 0);
        _channels = std::make_shared<biterpc::SvcChannels>();
        // 使用自定义服务名，验证接口从配置取信道而非写死 userService。
        _channels->setWatch("testUserService");
        _rpcAddress = "127.0.0.1:" + std::to_string(_rpcServer.listen_address().port);
        _channels->addNode("testUserService", _rpcAddress);
        auto online = [](std::string, std::string) {};
        auto offline = [](std::string, std::string) {};
        _watcher = std::make_shared<bitesvc::SvcWatcher>("http://127.0.0.1:1", online, offline);
        _impl = std::make_unique<GatewayServiceImpl>(_channels, _watcher, "testUserService");
        _impl->bindRoutes(_httpServer);
        _httpServer.new_task_queue = [] { return new httplib::ThreadPool(2); };
        const int port = _httpServer.bind_to_any_port("127.0.0.1");
        ASSERT_GT(port, 0);
        _httpThread = std::thread([this] { _httpServer.listen_after_bind(); });
        _httpServer.wait_until_ready();
        _client = std::make_unique<httplib::Client>("127.0.0.1", port);
        _client->set_connection_timeout(1, 0);
        _client->set_read_timeout(7, 0);
        _request["requestId"] = "gateway-request";
        for (const auto& field : GetParam().fields) {
            _request[field.first] = "value-" + field.first;
        }
    }

    void TearDown() override {
        // 先结束 HTTP 及其同步 RPC，再停止用户 RPC，最后才允许接口和测试服务析构。
        _httpServer.stop();
        if (_httpThread.joinable()) {
            _httpThread.join();
        }
        _rpcServer.Stop(0);
        _rpcServer.Join();
        // 日志 sink 借用本用例的输出流，释放流前先移除全局日志对象对它的引用。
        bitelog::g_logger = spdlog::default_logger();
    }

    httplib::Result post() {
        if (std::string(GetParam().method) == "GetUserInfo") {
            httplib::Params params;
            for (const auto& name : {"requestId", "sessionId", "userId"}) {
                if (_request.isMember(name)) {
                    params.emplace(name, _request[name].asString());
                }
            }
            // httplib 的查询参数编码保留 URL 中的 &, +、中文等业务值；接口仍使用 POST。
            return _client->Post(httplib::append_query_params(GetParam().path, params), "", "application/json");
        }
        std::string body;
        if (!bitejson::serialize(_request, &body)) {
            throw std::runtime_error("测试 JSON 序列化失败");
        }
        return _client->Post(GetParam().path, body, "application/json");
    }

    Json::Value expectResponse(const httplib::Result& response, int status, int errorCode) {
        EXPECT_TRUE(response);
        if (!response) {
            return Json::Value();
        }
        EXPECT_EQ(response->status, status);
        EXPECT_NE(response->get_header_value("Content-Type").find("application/json"), std::string::npos);
        Json::Value body;
        std::string error;
        EXPECT_TRUE(bitejson::unserialize(response->body, &body, &error));
        EXPECT_EQ(body["errorCode"].asInt(), errorCode);
        EXPECT_TRUE(body["errorMsg"].isString());
        return body;
    }

    RecordingUserService _userService;  // 由 RPC 服务器借用，测试负责其生存期。
    brpc::Server _rpcServer;  // 本机真实 RPC 服务，模拟后端边界。
    std::ostringstream _logs;  // 当前测试的脚手架日志，用于检查敏感信息未被输出。
    std::shared_ptr<biterpc::SvcChannels> _channels;  // 真实脚手架信道管理器。
    std::shared_ptr<bitesvc::SvcWatcher> _watcher;  // 未启动的监控对象，不依赖 Etcd。
    std::unique_ptr<GatewayServiceImpl> _impl;  // 持有全部真实网关路由回调。
    httplib::Server _httpServer;  // 本机真实 HTTP 服务。
    std::thread _httpThread;  // 监听线程，在 TearDown 中结束。
    std::unique_ptr<httplib::Client> _client;  // 调用真实 HTTP 接口的客户端。
    std::string _rpcAddress;  // 当前测试的 RPC 节点地址，供下线场景移除。
    Json::Value _request;  // 当前接口的 HTTP 请求字段。
};

TEST_P(GatewayUserServiceTest, ForwardsExactFieldsAndReturnsDocumentedJson) {
    const auto body = expectResponse(post(), 200, 0);
    EXPECT_EQ(body["requestId"].asString(), "gateway-request");
    EXPECT_EQ(body["errorMsg"].asString(), "");
    const auto calls = _userService.calls();
    const bool needsAuth = std::string(GetParam().method) == "Logout"
        || std::string(GetParam().method) == "GetUserInfo";
    ASSERT_EQ(calls.size(), needsAuth ? 2U : 1U);
    if (needsAuth) {
        EXPECT_EQ(calls.front().method, "IsSessionValid");
        rpc::IsSessionValidRequest validRequest;
        ASSERT_TRUE(validRequest.ParseFromString(calls.front().body));
        EXPECT_EQ(validRequest.request_id(), "gateway-request");
        EXPECT_EQ(validRequest.session_id(), _request["sessionId"].asString());
    }
    EXPECT_EQ(calls.back().method, GetParam().method);
    const auto* method = rpc::UserService::descriptor()->FindMethodByName(GetParam().method);
    const auto& prototype = _userService.GetRequestPrototype(method);
    std::unique_ptr<google::protobuf::Message> request(prototype.New());
    ASSERT_TRUE(request->ParseFromString(calls.back().body));
    const auto* reflection = request->GetReflection();
    EXPECT_EQ(reflection->GetString(*request, request->GetDescriptor()->FindFieldByName("request_id")),
              "gateway-request");
    for (const auto& field : GetParam().fields) {
        EXPECT_EQ(reflection->GetString(*request, request->GetDescriptor()->FindFieldByName(field.second)),
                  _request[field.first].asString());
    }
    const std::string methodName = GetParam().method;
    if (methodName == "PasswdLogin") {
        EXPECT_EQ(body["result"]["sessionId"].asString(), "password-session");
    } else if (methodName == "VcodeLogin") {
        EXPECT_EQ(body["result"]["sessionId"].asString(), "verify-session");
    } else if (methodName == "GetCode") {
        EXPECT_EQ(body["result"]["codeId"].asString(), "email-code-id");
        EXPECT_EQ(body["result"].size(), 1U);
    } else if (methodName == "GetUserInfo") {
        const auto& user = body["result"]["userInfo"];
        EXPECT_EQ(user["userId"].asString(), "owner-user");
        EXPECT_EQ(user["nickname"].asString(), "用户昵称");
        EXPECT_EQ(user["email"].asString(), "owner@example.com");
        EXPECT_EQ(user.size(), 3U);
    } else {
        EXPECT_FALSE(body.isMember("result"));
    }
    EXPECT_EQ(body.size(), body.isMember("result") ? 4U : 3U);
    EXPECT_EQ(_logs.str().find("value-password"), std::string::npos);
    EXPECT_EQ(_logs.str().find("value-verifyCode"), std::string::npos);
    EXPECT_EQ(_logs.str().find("value-sessionId"), std::string::npos);
}

TEST_P(GatewayUserServiceTest, PreservesBackendBusinessErrorsWithoutSuccessResult) {
    _userService.setBehavior(GetParam().method, RecordingUserService::Behavior::BUSINESS_ERROR);
    const auto body = expectResponse(post(), 200, static_cast<int>(ErrorCode::USER_REDIS_ERROR));
    EXPECT_EQ(body["requestId"].asString(), "gateway-request");
    EXPECT_EQ(body["errorMsg"].asString(), "Redis操作失败");
    EXPECT_FALSE(body.isMember("result"));
}

TEST_P(GatewayUserServiceTest, ReportsMissingNodesBeforeCallingBackend) {
    _channels->delNode("testUserService", _rpcAddress);
    const auto body = expectResponse(post(), 503, 503);
    EXPECT_EQ(body["requestId"].asString(), "gateway-request");
    EXPECT_TRUE(_userService.calls().empty());
}

TEST_P(GatewayUserServiceTest, ReportsRpcFailureAndDoesNotRetry) {
    _userService.setBehavior(GetParam().method, RecordingUserService::Behavior::TRANSPORT_ERROR);
    const auto body = expectResponse(post(), 503, 503);
    EXPECT_FALSE(body.isMember("result"));
    const auto calls = _userService.calls();
    EXPECT_EQ(calls.size(), std::string(GetParam().method) == "Logout"
              || std::string(GetParam().method) == "GetUserInfo" ? 2U : 1U);
}

TEST_P(GatewayUserServiceTest, PreservesOriginalHttpRequestId) {
    _userService.setBehavior(GetParam().method, RecordingUserService::Behavior::WRONG_REQUEST_ID);
    const auto body = expectResponse(post(), 200, 0);
    EXPECT_EQ(body["requestId"].asString(), "gateway-request");
}

TEST_P(GatewayUserServiceTest, RejectsMissingHttpFieldsBeforeRpc) {
    const auto savedRequest = _request;
    for (const auto& field : GetParam().fields) {
        _request = savedRequest;
        _request.removeMember(field.first);
        expectResponse(post(), 400, 400);
        EXPECT_TRUE(_userService.calls().empty());
    }
    _request = savedRequest;
    _request.removeMember("requestId");
    expectResponse(post(), 400, 400);
    EXPECT_TRUE(_userService.calls().empty());
}

TEST_P(GatewayUserServiceTest, ValidatesJsonTypesOrQueryProtocolAndAuthFailures) {
    const std::string method = GetParam().method;
    if (method == "GetUserInfo") {
        for (const auto& path : {
            "/api/user/info?requestId=a&requestId=b&sessionId=s&userId=u",
            "/api/user/info?requestId=a&sessionId=s&sessionId=b&userId=u",
            "/api/user/info?requestId=a&sessionId=s&userId=u&userId=b"}) {
            expectResponse(_client->Post(path, "", "application/json"), 400, 400);
        }
        std::string body;
        ASSERT_TRUE(bitejson::serialize(_request, &body));
        expectResponse(_client->Post(GetParam().path, body, "application/json"), 400, 400);
        const auto getResponse = _client->Get("/api/user/info?requestId=a&sessionId=s&userId=u");
        ASSERT_TRUE(getResponse);
        EXPECT_EQ(getResponse->status, 404);
    } else {
        for (const auto& text : {"", "{broken", "[]", "null", "true", "\"text\""}) {
            expectResponse(_client->Post(GetParam().path, text, "application/json"), 400, 400);
        }
        const auto saved = _request;
        for (const auto& field : GetParam().fields) {
            for (const Json::Value& value : {Json::Value(), Json::Value(1), Json::Value(false),
                                           Json::Value(Json::objectValue), Json::Value(Json::arrayValue)}) {
                _request = saved;
                _request[field.first] = value;
                expectResponse(post(), 400, 400);
            }
        }
        _request = saved;
        _request["requestId"] = 123;
        expectResponse(post(), 400, 400);
        _request["requestId"] = "";
        expectResponse(post(), 400, 400);
        _request = saved;
    }
    EXPECT_TRUE(_userService.calls().empty());
    if (method == "Logout" || method == "GetUserInfo") {
        for (const auto behavior : {RecordingUserService::Behavior::INVALID_SESSION,
                                  RecordingUserService::Behavior::BUSINESS_ERROR,
                                  RecordingUserService::Behavior::TRANSPORT_ERROR,
                                  RecordingUserService::Behavior::EMPTY_USER_ID}) {
            _userService.setBehavior("IsSessionValid", behavior);
            const auto response = post();
            ASSERT_TRUE(response);
            Json::Value body;
            std::string error;
            ASSERT_TRUE(bitejson::unserialize(response->body, &body, &error));
            EXPECT_NE(body["errorCode"].asInt(), 0);
            EXPECT_FALSE(body.isMember("result"));
            if (behavior == RecordingUserService::Behavior::INVALID_SESSION) {
                EXPECT_EQ(response->status, 401);
                EXPECT_EQ(body["errorCode"].asInt(), static_cast<int>(ErrorCode::USER_SESSION_INVALID));
            }
        }
        for (const auto& call : _userService.calls()) {
            EXPECT_EQ(call.method, "IsSessionValid");
        }
    } else if (method == "PasswdLogin" || method == "GetCode" || method == "VcodeLogin") {
        _userService.setBehavior(method, RecordingUserService::Behavior::EMPTY_RESULT);
        expectResponse(post(), 500, 500);
    }
}


TEST_P(GatewayUserServiceTest, RejectsSuccessfulResponseWithoutRequiredResult) {
    const std::string method = GetParam().method;
    _userService.setBehavior(method, RecordingUserService::Behavior::EMPTY_RESULT);
    if (method == "PasswdLogin" || method == "GetCode" || method == "VcodeLogin" || method == "GetUserInfo") {
        const auto body = expectResponse(post(), 500, 500);
        EXPECT_FALSE(body.isMember("result"));
    } else {
        expectResponse(post(), 200, 0);
    }
}

class GatewayStaticFilesTest : public testing::Test {
protected:
    void SetUp() override {
        bitelog::g_logger = spdlog::default_logger();
        bitelog::g_logger->set_level(spdlog::level::critical);
        // canonical 解析真实可执行文件目录，按部署约定定位 www，不从固定源码路径读取资源。
        _www = std::filesystem::canonical("/proc/self/exe").parent_path() / "www";
        _createdDirectory = std::filesystem::create_directory(_www);
        const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
        _filename = "gatewayStatic_" + std::to_string(suffix) + ".html";
        ASSERT_TRUE(biteutil::FUTIL::write((_www / _filename).string(), "<html>gateway-static</html>"));
        auto channels = std::make_shared<biterpc::SvcChannels>();
        auto online = [](std::string, std::string) {};
        auto offline = [](std::string, std::string) {};
        auto watcher = std::make_shared<bitesvc::SvcWatcher>("http://127.0.0.1:1", online, offline);
        _impl = std::make_unique<GatewayServiceImpl>(channels, watcher);
        _impl->bindRoutes(_server);
        _server.new_task_queue = [] { return new httplib::ThreadPool(2); };
        const int port = _server.bind_to_any_port("127.0.0.1");
        ASSERT_GT(port, 0);
        _thread = std::thread([this] { _server.listen_after_bind(); });
        _server.wait_until_ready();
        _client = std::make_unique<httplib::Client>("127.0.0.1", port);
        _client->set_read_timeout(2, 0);
    }

    void TearDown() override {
        _server.stop();
        if (_thread.joinable()) {
            _thread.join();
        }
        if (!_filename.empty()) {
            std::filesystem::remove(_www / _filename);
        }
        if (_createdDirectory) {
            std::filesystem::remove(_www);
        }
    }

    std::filesystem::path _www;  // 可执行文件旁的静态目录。
    std::string _filename;  // 测试独占的文件名，清理时只删除此文件。
    bool _createdDirectory = false;  // 只在测试创建目录时回收空目录，保留已有资源。
    std::unique_ptr<GatewayServiceImpl> _impl;  // HTTP 回调的所有者。
    httplib::Server _server;  // 静态资源和 API 共用的 HTTP 服务器。
    std::thread _thread;  // 监听线程，清理文件前先回收。
    std::unique_ptr<httplib::Client> _client;  // HTTP 请求客户端。
};

// 静态资源挂载后，健康检查和业务路由仍应按各自的协议响应。
TEST_F(GatewayStaticFilesTest, ServesStaticFilesFromRootAndPreservesOtherRoutes) {
    //1.读取测试页面，确认静态文件和健康检查可以同时访问。
    const auto resource = _client->Get("/" + _filename);
    ASSERT_TRUE(resource);
    EXPECT_EQ(resource->status, 200);
    EXPECT_EQ(resource->body, "<html>gateway-static</html>");
    const auto health = _client->Get("/health");
    ASSERT_TRUE(health);
    EXPECT_EQ(health->status, 200);

    //2.三个业务接口都应拒绝缺少请求 ID 的空对象。
    for (const std::string& path : {"/api/file/upload/info", "/api/db/connect", "/api/ai/models"}) {
        const auto response = _client->Post(path, "{}", "application/json");
        ASSERT_TRUE(response);
        EXPECT_EQ(response->status, 400);
    }
}

INSTANTIATE_TEST_SUITE_P(UserHttpApis, GatewayUserServiceTest, testing::ValuesIn(userApis()),
    [](const testing::TestParamInfo<UserApi>& info) { return info.param.method; });

}  // namespace
}  // namespace GatewayService
