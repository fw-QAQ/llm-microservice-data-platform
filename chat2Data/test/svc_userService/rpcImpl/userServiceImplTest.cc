#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <google/protobuf/descriptor.h>
#include <google/protobuf/message.h>
#include <google/protobuf/util/json_util.h>

#include "notifyRpcTestServer.h"
#include "sessionData.h"
#include "sessionManager.h"
#include "testSupport.h"
#include "userBusiness.h"
#include "userData.h"
#include "userEntity.h"
#include "userServiceImpl.h"
#include "verifyCodeData.h"

namespace userService::test {
namespace {

using chat2Data::ErrorCode;
namespace rpc = chat2Data::userService;

class CountingClosure : public google::protobuf::Closure {
public:
    void Run() override {
        ++_calls;
    }

    int _calls = 0;  // 不自删除的栈上回调，统计每次 RPC 返回前的调用次数。
};

class UserServiceImplTest : public DataTest {
protected:
    void SetUp() override {
        DataTest::SetUp();
        _users = std::make_shared<UserData>(_database, _redis);
        _sessions = std::make_shared<SessionData>(_database, _redis);
        _manager = std::make_shared<SessionManager>(_sessions, _users);
        _codes = std::make_shared<VerifyCodeData>(_redis);
        _notifyRpc = NotifyRpcTestServer::instance();
        _notifyRpc->reset();
        _channels = _notifyRpc->channels();
        _business = std::make_shared<UserBusiness>(_manager, _users, _codes, _channels);
        _service = std::make_unique<UserServiceImpl>(_business);
    }

    void invoke(const std::string& name, const google::protobuf::Message& request,
                google::protobuf::Message& response, ErrorCode expectedCode = ErrorCode::SUCCESS) {
        SCOPED_TRACE(name);
        const auto* method = _service->GetDescriptor()->FindMethodByName(name);
        ASSERT_NE(method, nullptr);
        CountingClosure done;
        // CallMethod 通过生成代码分发到实际覆盖方法，同时验证服务描述符与实现的对应关系。
        EXPECT_NO_THROW(_service->CallMethod(method, nullptr, &request, &response, &done));
        EXPECT_EQ(done._calls, 1);
        const auto* fields = response.GetDescriptor();
        const auto* reflection = response.GetReflection();
        EXPECT_EQ(reflection->GetString(response, fields->FindFieldByName("request_id")),
            request.GetReflection()->GetString(request, request.GetDescriptor()->FindFieldByName("request_id")));
        EXPECT_EQ(reflection->GetInt32(response, fields->FindFieldByName("error_code")),
            static_cast<std::int32_t>(expectedCode));
        EXPECT_EQ(reflection->GetString(response, fields->FindFieldByName("error_msg")),
            expectedCode == ErrorCode::SUCCESS ? "" : chat2Data::error2String(expectedCode));
        if (expectedCode != ErrorCode::SUCCESS) {
            // 失败响应不能残留 result、is_valid 或 user_id；proto3 标量默认值不列为已填充字段。
            std::vector<const google::protobuf::FieldDescriptor*> populated;
            reflection->ListFields(response, &populated);
            for (const auto* field : populated) {
                EXPECT_TRUE(field->name() == "request_id" || field->name() == "error_code"
                    || field->name() == "error_msg") << field->name();
            }
        }
        std::string wire;
        ASSERT_TRUE(response.SerializeToString(&wire));
        std::unique_ptr<google::protobuf::Message> decoded(response.New());
        ASSERT_TRUE(decoded->ParseFromString(wire));
        EXPECT_EQ(decoded->SerializeAsString(), response.SerializeAsString());
    }

    std::unique_ptr<google::protobuf::Message> requestFor(const google::protobuf::MethodDescriptor* method,
                                                        const UserInfo& user, const VerifyCodeInfo& code) {
        std::unique_ptr<google::protobuf::Message> request(_service->GetRequestPrototype(method).New());
        const std::unordered_map<std::string, std::string> values = {
            {"request_id", "rpc-test"}, {"nickname", user._nickname}, {"email", user._email},
            {"password", "correct-password"}, {"username", user._nickname}, {"session_id", code._codeId},
            {"verify_code", code._code}, {"code_id", code._codeId}, {"user_id", ""}
        };
        for (int index = 0; index < request->GetDescriptor()->field_count(); ++index) {
            const auto* field = request->GetDescriptor()->field(index);
            request->GetReflection()->SetString(request.get(), field, values.at(field->name()));
        }
        return request;
    }

    UserInfo registerUser() {
        auto user = makeUser();
        user._userId = _business->registerUser(user._nickname, "correct-password", user._email);
        _userIds.push_back(user._userId);
        _keys.push_back("user:" + user._userId);
        return user;
    }

    void trackSession(const std::string& sessionId) {
        _sessionIds.push_back(sessionId);
        _keys.push_back("session:" + sessionId);
    }

    std::shared_ptr<UserData> _users;  // 本用例的真实用户数据层。
    std::shared_ptr<SessionData> _sessions;  // 本用例的会话数据层，观察登录与退出结果。
    std::shared_ptr<SessionManager> _manager;  // 与业务层共享的会话管理器。
    std::shared_ptr<VerifyCodeData> _codes;  // 读取测试验证码及验证原子消费结果。
    std::shared_ptr<NotifyRpcTestServer> _notifyRpc;  // 本机通知服务，不连接 SMTP。
    std::shared_ptr<biterpc::SvcChannels> _channels;  // 待测业务调用的通知服务信道。
    std::shared_ptr<UserBusiness> _business;  // 外部构造并注入的真实业务对象。
    std::unique_ptr<UserServiceImpl> _service;  // 待测 RPC 实现，销毁早于其业务依赖。
};

TEST(UserServiceConstructionTest, RejectsMissingBusinessDependency) {
    expectError([] { UserServiceImpl service(nullptr); }, ErrorCode::USER_INVALID_ARGUMENT);
}

TEST(UserProtocolTest, PreservesAllResponseFieldsAndNumbers) {
    const std::unordered_map<std::string, std::vector<std::string>> responseFields = {
        {"ValidNickname", {}}, {"ValidEmail", {}}, {"UserRegister", {}}, {"SessionLogin", {}},
        {"PasswdLogin", {"result"}}, {"GetCode", {"result"}}, {"VcodeLogin", {"result"}},
        {"Logout", {}}, {"GetUserInfo", {"result"}}, {"IsSessionValid", {"is_valid", "user_id"}}
    };
    const auto* service = rpc::UserService::descriptor();
    ASSERT_EQ(service->method_count(), 10);
    EXPECT_EQ(service->file()->message_type_count(), 25);
    EXPECT_EQ(service->full_name(), "chat2Data.userService.UserService");
    for (int index = 0; index < service->method_count(); ++index) {
        const auto* method = service->method(index);
        SCOPED_TRACE(method->name());
        ASSERT_EQ(responseFields.count(method->name()), 1U);
        std::vector<std::string> expected = {"request_id", "error_code", "error_msg"};
        const auto& additional = responseFields.at(method->name());
        expected.insert(expected.end(), additional.begin(), additional.end());
        const auto* response = method->output_type();
        ASSERT_EQ(response->field_count(), static_cast<int>(expected.size()));
        for (std::size_t fieldIndex = 0; fieldIndex < expected.size(); ++fieldIndex) {
            const auto* field = response->field(static_cast<int>(fieldIndex));
            EXPECT_EQ(field->name(), expected[fieldIndex]);
            EXPECT_EQ(field->number(), static_cast<int>(fieldIndex) + 1);
        }
    }
    const auto* publicInfo = rpc::UserInfo::descriptor();
    ASSERT_EQ(publicInfo->field_count(), 3);
    EXPECT_EQ(publicInfo->field(0)->name(), "user_id");
    EXPECT_EQ(publicInfo->field(1)->name(), "nickname");
    EXPECT_EQ(publicInfo->field(2)->name(), "email");
    const auto* userInfoResult = rpc::GetUserInfoResult::descriptor();
    ASSERT_EQ(userInfoResult->field_count(), 1);
    EXPECT_EQ(userInfoResult->field(0)->name(), "user_info");
    EXPECT_EQ(userInfoResult->field(0)->message_type(), publicInfo);
    EXPECT_EQ(rpc::PasswdLoginResult::descriptor()->field_count(), 1);
    EXPECT_EQ(rpc::PasswdLoginResult::descriptor()->field(0)->name(), "session_id");
    EXPECT_EQ(rpc::VcodeLoginResult::descriptor()->field_count(), 1);
    EXPECT_EQ(rpc::VcodeLoginResult::descriptor()->field(0)->name(), "session_id");
    EXPECT_EQ(rpc::GetCodeResult::descriptor()->field_count(), 1);
    EXPECT_EQ(rpc::GetCodeResult::descriptor()->field(0)->name(), "code_id");
}

TEST_F(UserServiceImplTest, RejectsEveryMissingRequiredFieldAndRunsClosureOnce) {
    // 字段检查由下层负责；后端不可达时也应优先返回参数错误，并保持完成回调只执行一次。
    auto unavailableRedis = biteredis::RedisFactory::create(badRedisSettings());
    auto users = std::make_shared<UserData>(_database, unavailableRedis);
    auto sessions = std::make_shared<SessionData>(_database, unavailableRedis);
    auto manager = std::make_shared<SessionManager>(sessions, users);
    auto codes = std::make_shared<VerifyCodeData>(unavailableRedis);
    _service = std::make_unique<UserServiceImpl>(std::make_shared<UserBusiness>(manager, users, codes, _channels));
    const auto user = makeUser();
    const auto code = makeCode();
    const auto* service = _service->GetDescriptor();
    for (int methodIndex = 0; methodIndex < service->method_count(); ++methodIndex) {
        const auto* method = service->method(methodIndex);
        for (int fieldIndex = 1; fieldIndex < method->input_type()->field_count(); ++fieldIndex) {
            const auto* field = method->input_type()->field(fieldIndex);
            if (field->name() == "user_id") {
                continue;  // 获取本人信息允许省略目标用户 ID。
            }
            SCOPED_TRACE(field->name());
            auto request = requestFor(method, user, code);
            request->GetReflection()->ClearField(request.get(), field);
            std::unique_ptr<google::protobuf::Message> response(_service->GetResponsePrototype(method).New());
            // 填入上次响应的数据，验证各方法入口会清除旧结果和旧状态。
            const auto* result = response->GetDescriptor()->FindFieldByName("result");
            if (result != nullptr) {
                response->GetReflection()->MutableMessage(response.get(), result);
            }
            const auto* isValid = response->GetDescriptor()->FindFieldByName("is_valid");
            if (isValid != nullptr) {
                response->GetReflection()->SetBool(response.get(), isValid, true);
                response->GetReflection()->SetString(response.get(),
                    response->GetDescriptor()->FindFieldByName("user_id"), "previous-user");
            }
            invoke(method->name(), *request, *response, ErrorCode::USER_INVALID_ARGUMENT);
        }
    }
}

TEST_F(UserServiceImplTest, ConvertsRedisExceptionsForAllTenRpcs) {
    auto unavailableRedis = biteredis::RedisFactory::create(badRedisSettings());
    auto users = std::make_shared<UserData>(_database, unavailableRedis);
    auto sessions = std::make_shared<SessionData>(_database, unavailableRedis);
    auto manager = std::make_shared<SessionManager>(sessions, users);
    auto codes = std::make_shared<VerifyCodeData>(unavailableRedis);
    _service = std::make_unique<UserServiceImpl>(std::make_shared<UserBusiness>(manager, users, codes, _channels));
    const auto user = makeUser();
    const auto code = makeCode();
    const auto* service = _service->GetDescriptor();
    for (int index = 0; index < service->method_count(); ++index) {
        const auto* method = service->method(index);
        auto request = requestFor(method, user, code);
        std::unique_ptr<google::protobuf::Message> response(_service->GetResponsePrototype(method).New());
        invoke(method->name(), *request, *response, ErrorCode::USER_REDIS_ERROR);
    }
}

TEST_F(UserServiceImplTest, ConvertsMysqlExceptionsWithoutReportingBusinessSuccess) {
    auto unavailableDatabase = biteodb::DBFactory::mysql(badMysqlSettings());
    auto users = std::make_shared<UserData>(unavailableDatabase, _redis);
    auto sessions = std::make_shared<SessionData>(unavailableDatabase, _redis);
    auto manager = std::make_shared<SessionManager>(sessions, users);
    _service = std::make_unique<UserServiceImpl>(std::make_shared<UserBusiness>(manager, users, _codes));
    const auto user = makeUser();
    auto code = makeCode();
    code._email = user._email;
    _codes->saveVerifyCode(code);
    const auto* service = _service->GetDescriptor();
    for (int index = 0; index < service->method_count(); ++index) {
        const auto* method = service->method(index);
        if (method->name() == "GetCode") {
            continue;  // 获取验证码只访问 Redis，不能期望它因 MySQL 不可用失败。
        }
        auto request = requestFor(method, user, code);
        std::unique_ptr<google::protobuf::Message> response(_service->GetResponsePrototype(method).New());
        invoke(method->name(), *request, *response, ErrorCode::USER_MYSQL_ERROR);
    }
}

TEST_F(UserServiceImplTest, ChecksUniquenessAndRegistersWithoutAddingResultFields) {
    auto user = makeUser();
    rpc::ValidNicknameRequest nicknameRequest;
    nicknameRequest.set_request_id("nickname-request");
    nicknameRequest.set_nickname(user._nickname);
    rpc::ValidNicknameResponse nicknameResponse;
    invoke("ValidNickname", nicknameRequest, nicknameResponse);
    rpc::ValidEmailRequest emailRequest;
    emailRequest.set_request_id("email-request");
    emailRequest.set_email(user._email);
    rpc::ValidEmailResponse emailResponse;
    invoke("ValidEmail", emailRequest, emailResponse);

    rpc::UserRegisterRequest registerRequest;
    registerRequest.set_request_id("register-request");
    registerRequest.set_nickname(user._nickname);
    registerRequest.set_password("correct-password");
    registerRequest.set_email(user._email);
    rpc::UserRegisterResponse registerResponse;
    invoke("UserRegister", registerRequest, registerResponse);
    const auto stored = _users->getUserByNickname(user._nickname);
    ASSERT_TRUE(stored);
    _userIds.push_back(stored->_userId);
    _keys.push_back("user:" + stored->_userId);
    EXPECT_EQ(stored->_email, user._email);
    EXPECT_NE(stored->_password, registerRequest.password());
    EXPECT_EQ(stored->_status, UserStatus::OFFLINE);
    invoke("ValidNickname", nicknameRequest, nicknameResponse, ErrorCode::USER_NICKNAME_EXISTS);
    invoke("ValidEmail", emailRequest, emailResponse, ErrorCode::USER_EMAIL_EXISTS);
    invoke("UserRegister", registerRequest, registerResponse, ErrorCode::USER_NICKNAME_EXISTS);
    registerRequest.set_nickname("other-" + user._nickname);
    invoke("UserRegister", registerRequest, registerResponse, ErrorCode::USER_EMAIL_EXISTS);
    // 成功复用曾经失败的响应时，旧错误描述必须清除。
    nicknameRequest.set_nickname("free-" + user._nickname);
    invoke("ValidNickname", nicknameRequest, nicknameResponse);
}

TEST_F(UserServiceImplTest, PasswordLoginSupportsNicknameAndEmailAndClearsFailedResult) {
    const auto user = registerUser();
    rpc::PasswdLoginRequest request;
    request.set_request_id("password-request");
    request.set_username(user._nickname);
    request.set_password("correct-password");
    rpc::PasswdLoginResponse response;
    invoke("PasswdLogin", request, response);
    ASSERT_TRUE(response.has_result());
    const auto firstSession = response.result().session_id();
    ASSERT_FALSE(firstSession.empty());
    trackSession(firstSession);
    EXPECT_EQ(_manager->getUserId(firstSession), user._userId);
    request.set_username(user._email);
    invoke("PasswdLogin", request, response);
    trackSession(response.result().session_id());
    EXPECT_NE(response.result().session_id(), firstSession);
    EXPECT_TRUE(_manager->isSessionValid(response.result().session_id()));
    request.set_password("wrong-password");
    invoke("PasswdLogin", request, response, ErrorCode::USER_PASSWORD_MISMATCH);
    EXPECT_FALSE(response.has_result());
    request.set_password(std::string(73, 'x'));
    invoke("PasswdLogin", request, response, ErrorCode::USER_INVALID_ARGUMENT);
}

TEST_F(UserServiceImplTest, SessionLoginRestoresOnlineStatusUsingTheExistingSession) {
    const auto user = registerUser();
    const auto session = makeSession(user._userId);
    _sessions->saveSession(session);
    EXPECT_FALSE(_manager->isSessionValid(session._sessionId));
    rpc::SessionLoginRequest request;
    request.set_request_id("session-login-request");
    request.set_session_id(session._sessionId);
    rpc::SessionLoginResponse response;
    invoke("SessionLogin", request, response);
    EXPECT_TRUE(_manager->isSessionValid(session._sessionId));
    EXPECT_EQ(loadUser(user._userId)->getStatus(), UserStatus::ONLINE);
    invoke("SessionLogin", request, response);
    request.set_session_id("missing-" + session._sessionId);
    invoke("SessionLogin", request, response, ErrorCode::USER_SESSION_INVALID);
}

TEST_F(UserServiceImplTest, ReturnsOnlyCodeIdAndLogsInWithBoundCodeExactlyOnce) {
    const auto user = registerUser();
    rpc::GetCodeRequest codeRequest;
    codeRequest.set_request_id("code-request");
    codeRequest.set_email(user._email);
    rpc::GetCodeResponse codeResponse;
    invoke("GetCode", codeRequest, codeResponse);
    ASSERT_TRUE(codeResponse.has_result());
    const auto codeId = codeResponse.result().code_id();
    ASSERT_FALSE(codeId.empty());
    _keys.push_back("verifyCode:" + codeId);
    const auto code = _codes->getVerifyCodeById(codeId);
    ASSERT_TRUE(code);
    EXPECT_EQ(code->_email, user._email);
    EXPECT_EQ(code->_code.size(), 6U);
    const auto requests = _notifyRpc->requests();
    ASSERT_EQ(requests.size(), 1U);
    EXPECT_EQ(requests[0].request_id(), codeId);
    EXPECT_EQ(requests[0].email(), user._email);
    EXPECT_EQ(requests[0].code(), code->_code);
    rpc::VcodeLoginRequest loginRequest;
    loginRequest.set_request_id("code-login-request");
    loginRequest.set_email(user._email);
    loginRequest.set_verify_code(code->_code);
    loginRequest.set_code_id(codeId);
    rpc::VcodeLoginResponse loginResponse;
    loginRequest.set_email("other@test.invalid");
    invoke("VcodeLogin", loginRequest, loginResponse, ErrorCode::USER_VERIFY_CODE_INVALID);
    loginRequest.set_email(user._email);
    invoke("VcodeLogin", loginRequest, loginResponse);
    EXPECT_EQ(_redis->exists("verifyCode:" + codeId), 0);
    ASSERT_TRUE(loginResponse.has_result());
    trackSession(loginResponse.result().session_id());
    EXPECT_EQ(_manager->getUserId(loginResponse.result().session_id()), user._userId);
    invoke("VcodeLogin", loginRequest, loginResponse, ErrorCode::USER_VERIFY_CODE_INVALID);
    EXPECT_FALSE(loginResponse.has_result());
    // 邮件子服务尚未接入，不将这里的成功解释为邮件投递成功。
}

TEST_F(UserServiceImplTest, LogoutDeletesOnlyTheRequestedSessionAndAllowsRepeatedCalls) {
    const auto user = registerUser();
    const auto firstSession = _business->passwordLogin(user._nickname, "correct-password");
    trackSession(firstSession);
    const auto otherSession = _business->passwordLogin(user._nickname, "correct-password");
    trackSession(otherSession);
    rpc::LogoutRequest request;
    request.set_request_id("logout-request");
    request.set_session_id(firstSession);
    rpc::LogoutResponse response;
    invoke("Logout", request, response);
    EXPECT_FALSE(_sessions->getSessionById(firstSession));
    EXPECT_TRUE(_manager->isSessionValid(otherSession));
    invoke("Logout", request, response);
    request.set_session_id(otherSession);
    invoke("Logout", request, response);
    EXPECT_EQ(loadUser(user._userId)->getStatus(), UserStatus::OFFLINE);
}

TEST_F(UserServiceImplTest, ReturnsOnlyPublicInformationAndRejectsCrossUserAccess) {
    const auto user = registerUser();
    const auto sessionId = _business->passwordLogin(user._nickname, "correct-password");
    trackSession(sessionId);
    rpc::GetUserInfoRequest request;
    request.set_request_id("profile-request");
    request.set_session_id(sessionId);
    rpc::GetUserInfoResponse response;
    invoke("GetUserInfo", request, response);
    ASSERT_TRUE(response.has_result());
    ASSERT_TRUE(response.result().has_user_info());
    EXPECT_EQ(response.result().user_info().user_id(), user._userId);
    EXPECT_EQ(response.result().user_info().nickname(), user._nickname);
    EXPECT_EQ(response.result().user_info().email(), user._email);
    std::string json;
    ASSERT_TRUE(google::protobuf::util::MessageToJsonString(response, &json).ok());
    EXPECT_EQ(json.find("password"), std::string::npos);
    EXPECT_EQ(json.find("status"), std::string::npos);
    request.set_user_id(user._userId);
    invoke("GetUserInfo", request, response);
    request.set_user_id("different-user");
    invoke("GetUserInfo", request, response, ErrorCode::USER_ACCESS_DENIED);
    EXPECT_FALSE(response.has_result());
    request.clear_user_id();
    request.set_session_id("missing-" + sessionId);
    invoke("GetUserInfo", request, response, ErrorCode::USER_SESSION_INVALID);
}

TEST_F(UserServiceImplTest, InvalidSessionIsSuccessfulCheckWithNoUserId) {
    const auto user = registerUser();
    const auto session = makeSession(user._userId);
    _sessions->saveSession(session);
    rpc::IsSessionValidRequest request;
    request.set_request_id("validity-request");
    request.set_session_id(session._sessionId);
    rpc::IsSessionValidResponse response;
    response.set_user_id("previous-user");
    response.set_is_valid(true);
    invoke("IsSessionValid", request, response);
    EXPECT_FALSE(response.is_valid());
    EXPECT_TRUE(response.user_id().empty());
    _business->sessionLogin(session._sessionId);
    invoke("IsSessionValid", request, response);
    EXPECT_TRUE(response.is_valid());
    EXPECT_EQ(response.user_id(), user._userId);
    request.set_session_id("missing-" + session._sessionId);
    invoke("IsSessionValid", request, response);
    EXPECT_FALSE(response.is_valid());
    EXPECT_TRUE(response.user_id().empty());
    std::string owner = "previous-user";
    EXPECT_FALSE(_business->isSessionValid(request.session_id(), owner));
    EXPECT_TRUE(owner.empty());
    expectError([&] { _business->isSessionValid("", owner); }, ErrorCode::USER_INVALID_ARGUMENT);
    EXPECT_TRUE(owner.empty());
}

TEST_F(UserServiceImplTest, ConvertsBusinessFormatErrorsAndMissingOptionalDependency) {
    rpc::ValidNicknameRequest nicknameRequest;
    nicknameRequest.set_nickname(std::string(33, 'n'));
    rpc::ValidNicknameResponse nicknameResponse;
    invoke("ValidNickname", nicknameRequest, nicknameResponse, ErrorCode::USER_INVALID_ARGUMENT);
    nicknameRequest.set_nickname("   ");
    invoke("ValidNickname", nicknameRequest, nicknameResponse, ErrorCode::USER_INVALID_ARGUMENT);
    rpc::ValidEmailRequest emailRequest;
    emailRequest.set_email("invalid-email");
    rpc::ValidEmailResponse emailResponse;
    invoke("ValidEmail", emailRequest, emailResponse, ErrorCode::USER_INVALID_ARGUMENT);
    rpc::VcodeLoginRequest loginRequest;
    loginRequest.set_email("valid@test.invalid");
    loginRequest.set_verify_code("12x456");
    loginRequest.set_code_id("code-id");
    rpc::VcodeLoginResponse loginResponse;
    invoke("VcodeLogin", loginRequest, loginResponse, ErrorCode::USER_INVALID_ARGUMENT);
    _service = std::make_unique<UserServiceImpl>(std::make_shared<UserBusiness>(_manager, _users));
    rpc::GetCodeRequest request;
    request.set_email("valid@test.invalid");
    rpc::GetCodeResponse response;
    invoke("GetCode", request, response, ErrorCode::USER_INVALID_ARGUMENT);
}

TEST_F(UserServiceImplTest, KeepsBusinessAliveAndSupportsNullCompletionCallback) {
    _business.reset();
    const auto user = makeUser();
    rpc::ValidNicknameRequest request;
    request.set_nickname(user._nickname);
    rpc::ValidNicknameResponse response;
    EXPECT_NO_THROW(_service->ValidNickname(nullptr, &request, &response, nullptr));
    EXPECT_EQ(response.error_code(), static_cast<int>(ErrorCode::SUCCESS));
    EXPECT_TRUE(response.error_msg().empty());
}

TEST_F(UserServiceImplTest, ServesRealBrpcRequestsAndReturnsBusinessErrorsInTheProtocol) {
    const auto user = makeUser();
    brpc::Server server;
    ASSERT_EQ(server.AddService(_service.get(), brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    // 从服务器复制已有配置，共用它持有的消息工厂；旧版 BRPC 的默认构造会另分配工厂，
    // Start 复制配置时会覆盖服务器原指针。工厂仍由服务器析构释放，测试不另行删除。
    brpc::ServerOptions options = server.options();
    options.num_threads = 0;  // 沿用进程已有工作线程，避免尝试降低已经初始化的 bthread 并发度。
    // 使用本机临时端口，避免依赖固定端口或外部服务发现；服务所有权仍由本用例持有。
    ASSERT_EQ(server.Start("127.0.0.1:0", &options), 0);
    brpc::Channel channel;
    brpc::ChannelOptions channelOptions;
    channelOptions.timeout_ms = 3000;
    channelOptions.max_retry = 0;
    ASSERT_EQ(channel.Init(server.listen_address(), &channelOptions), 0);
    rpc::UserService_Stub stub(&channel);
    rpc::ValidNicknameRequest request;
    request.set_request_id("network-request");
    request.set_nickname(user._nickname);
    rpc::ValidNicknameResponse response;
    brpc::Controller controller;
    stub.ValidNickname(&controller, &request, &response, nullptr);
    EXPECT_FALSE(controller.Failed()) << controller.ErrorText();
    EXPECT_EQ(response.request_id(), request.request_id());
    EXPECT_EQ(response.error_code(), static_cast<int>(ErrorCode::SUCCESS));
    EXPECT_TRUE(response.error_msg().empty());
    controller.Reset();
    request.clear_nickname();
    stub.ValidNickname(&controller, &request, &response, nullptr);
    EXPECT_FALSE(controller.Failed()) << controller.ErrorText();
    EXPECT_EQ(response.error_code(), static_cast<int>(ErrorCode::USER_INVALID_ARGUMENT));
    EXPECT_EQ(response.error_msg(), chat2Data::error2String(ErrorCode::USER_INVALID_ARGUMENT));
    server.Stop(0);
    server.Join();
}

TEST_F(UserServiceImplTest, GetCodeReturnsNotifyRejectionWithoutCodeId) {
    _notifyRpc->setResponse(ErrorCode::NOTIFY_QUEUE_FULL);
    rpc::GetCodeRequest request;
    request.set_request_id("notify-rejected");
    request.set_email(makeCode()._email);
    rpc::GetCodeResponse response;
    response.mutable_result()->set_code_id("previous-code-id");
    invoke("GetCode", request, response, ErrorCode::NOTIFY_QUEUE_FULL);
    EXPECT_FALSE(response.has_result());
    const auto requests = _notifyRpc->requests();
    ASSERT_EQ(requests.size(), 1U);
    _keys.push_back("verifyCode:" + requests[0].request_id());
}

}  // namespace
}  // namespace userService::test
