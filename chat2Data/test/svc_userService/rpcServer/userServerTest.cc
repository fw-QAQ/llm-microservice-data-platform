#include <chrono>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <bite_scaffold/etcd.h>
#include <bite_scaffold/log.h>
#include <bite_scaffold/rpc.h>
#include <brpc/controller.h>
#include <gflags/gflags.h>

#include "sessionData.h"
#include "testSupport.h"
#include "userData.h"
#include "userServerBuilder.h"
#include "userService.pb.h"
#include "utils.h"

namespace userService::test {
namespace {

static constexpr auto TEST_DEADLINE = std::chrono::seconds(8);
namespace rpc = chat2Data::userService;

/** @brief 独占本机临时 TCP 端口，冲突测试持续持有，正常测试在启动前释放。 */
class PortReservation {
public:
    PortReservation() : _socket(::socket(AF_INET, SOCK_STREAM, 0)), _port(0) {
        if (_socket < 0) {
            throw std::runtime_error("创建端口预留套接字失败");
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t length = sizeof(address);
        if (::bind(_socket, reinterpret_cast<sockaddr*>(&address), length) != 0
            || ::listen(_socket, 1) != 0
            || ::getsockname(_socket, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
            release();
            throw std::runtime_error("预留临时 TCP 端口失败");
        }
        _port = ntohs(address.sin_port);
    }

    ~PortReservation() {
        release();
    }

    PortReservation(const PortReservation&) = delete;
    PortReservation& operator=(const PortReservation&) = delete;

    int port() const {
        return _port;
    }

    void release() {
        if (_socket >= 0) {
            ::close(_socket);
            _socket = -1;
        }
    }

private:
    int _socket;  // 持有已绑定并监听的独占套接字，-1 表示已释放。
    int _port;  // 系统分配的端口，释放后仍保留用于启动待测服务。
};

class UserServerConfigTest : public testing::Test {
protected:
    void SetUp() override {
        // 配置测试也会经过构建器日志，须和服务主程序一样先初始化脚手架日志。
        bitelog::g_logger = spdlog::default_logger();
        bitelog::g_logger->set_level(spdlog::level::critical);
    }

    UserServerBuilder configuredBuilder() {
        MysqlConfig mysqlConfig;
        mysqlConfig.host = "127.0.0.1";
        mysqlConfig.user = "test";
        mysqlConfig.db = "test";
        RedisConfig redisConfig;
        redisConfig.host = "127.0.0.1";
        RegisterCenterConfig registration;
        registration._etcdAddr = "http://127.0.0.1:2379";
        registration._serviceName = "userService";
        registration._serviceAddr = "127.0.0.1:9001";
        UserServerBuilder builder;
        builder.setMysqlConfig(mysqlConfig).setRedisConfig(redisConfig).setPort(9001)
            .setEtcdAddr(registration._etcdAddr).setRegisterCenterConfig(registration)
            .setWatchServices({"notifyService"});
        return builder;
    }
};

TEST_F(UserServerConfigTest, DelegatesMysqlValidationToFactoryWhenBuilding) {
    MysqlConfig config;
    config.host = "127.0.0.1";
    config.user = "test";
    config.db = "test";
    for (const auto field : {0, 1, 2, 3, 4, 5, 6}) {
        auto builder = configuredBuilder();
        auto invalid = config;
        if (field == 0) { invalid.host.clear(); }
        if (field == 1) { invalid.user.clear(); }
        if (field == 2) { invalid.db.clear(); }
        if (field == 3) { invalid.cset.clear(); }
        if (field == 4) { invalid.port = 0; }
        if (field == 5) { invalid.port = 65536; }
        if (field == 6) { invalid.connection_pool_size = 0; }
        EXPECT_EQ(&builder.setMysqlConfig(invalid), &builder);
        EXPECT_THROW(builder.build(), std::invalid_argument);
    }
}

TEST_F(UserServerConfigTest, DelegatesRedisValidationToFactoryWhenBuilding) {
    RedisConfig config;
    config.host = "127.0.0.1";
    for (const auto field : {0, 1, 2, 3, 4}) {
        auto builder = configuredBuilder();
        auto invalid = config;
        if (field == 0) { invalid.host.clear(); }
        if (field == 1) { invalid.port = 0; }
        if (field == 2) { invalid.port = 65536; }
        if (field == 3) { invalid.db = -1; }
        if (field == 4) { invalid.connection_pool_size = 0; }
        EXPECT_EQ(&builder.setRedisConfig(invalid), &builder);
        EXPECT_THROW(builder.build(), std::invalid_argument);
    }
}

TEST_F(UserServerConfigTest, RejectsIncompleteSettingsAndInvalidPortsOrServiceNamesAtBuild) {
    UserServerBuilder incomplete;
    EXPECT_THROW(incomplete.build(), std::invalid_argument);
    for (int port : {-1, 0, 65536}) {
        auto builder = configuredBuilder();
        EXPECT_EQ(&builder.setPort(port), &builder);
        EXPECT_THROW(builder.build(), std::invalid_argument);
    }
    auto noEtcd = configuredBuilder();
    EXPECT_EQ(&noEtcd.setEtcdAddr(""), &noEtcd);
    EXPECT_THROW(noEtcd.build(), std::invalid_argument);
    for (const auto& names : std::vector<std::vector<std::string>>{
        {}, {""}, {"notify/service"}, {"notify service"}, {"notify", "notify"}}) {
        auto builder = configuredBuilder();
        EXPECT_EQ(&builder.setWatchServices(names), &builder);
        EXPECT_THROW(builder.build(), std::invalid_argument);
    }
    RegisterCenterConfig config;
    config._etcdAddr = "http://127.0.0.1:2379";
    config._serviceName = "userService";
    config._serviceAddr = "127.0.0.1:9001";
    for (const auto& address : {"", ":9001", "host", "host:", "host:0", "host:-1", "host:+9001",
                               "host:65536", "host:9x", "host:99999999999999999999", "http://host:9001"}) {
        auto builder = configuredBuilder();
        auto invalid = config;
        invalid._serviceAddr = address;
        EXPECT_EQ(&builder.setRegisterCenterConfig(invalid), &builder);
        EXPECT_THROW(builder.build(), std::invalid_argument);
    }
    auto badName = configuredBuilder();
    config._serviceName = "/invalid";
    badName.setRegisterCenterConfig(config);
    EXPECT_THROW(badName.build(), std::invalid_argument);
    auto noRegistry = configuredBuilder();
    config._serviceName = "userService";
    config._etcdAddr.clear();
    noRegistry.setRegisterCenterConfig(config);
    EXPECT_THROW(noRegistry.build(), std::invalid_argument);
}

class UserServerTest : public DataTest {
protected:
    void SetUp() override {
        DataTest::SetUp();
#if defined(__SANITIZE_ADDRESS__)
        // 当前依赖组合在 bthread 切栈异常路径上产生 ASan 栈报告，测试用 pthread 执行业务代码。
        gflags::SetCommandLineOption("usercode_in_pthread", "true");
#endif
        const char* endpoint = std::getenv("ETCD_TEST_ENDPOINT");
        _etcdAddr = endpoint ? endpoint : "http://dev-etcd:2379";
        _serviceName = "userServerTest-" + chat2Data::Utils::uuid();
        _notifyName = "notifyServerTest-" + chat2Data::Utils::uuid();
        _client = std::make_unique<etcd::SyncClient>(_etcdAddr);
        _client->set_grpc_timeout(std::chrono::seconds(1));
        ASSERT_TRUE(_client->head().is_ok());
    }

    UserServerBuilder configuredBuilder(int port) {
        RegisterCenterConfig registration;
        registration._etcdAddr = _etcdAddr;
        registration._serviceName = _serviceName;
        registration._serviceAddr = "127.0.0.1:" + std::to_string(port);
        UserServerBuilder builder;
        builder.setMysqlConfig(_mysqlSettings).setRedisConfig(_redisSettings)
            .setPort(port).setRegisterCenterConfig(registration).setEtcdAddr(_etcdAddr)
            .setWatchServices({_notifyName});
        return builder;
    }

    bool waitForNodeCount(std::size_t count) {
        // Provider 停止续租后由 Etcd 的 3 秒租约移除节点，等待实际事件而非要求立即消失。
        const auto deadline = std::chrono::steady_clock::now() + TEST_DEADLINE;
        do {
            const auto response = _client->ls("/" + _serviceName + "/");
            if (!response.is_ok()) {
                return false;
            }
            if (response.values().size() == count) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    }

    std::string _etcdAddr;  // 本用例使用的真实 Etcd 测试地址。
    std::string _serviceName;  // 唯一服务前缀，防止与其他测试或实际服务节点相互影响。
    std::string _notifyName;  // 唯一通知服务前缀，驱动本实例的节点上线/下线回调。
    std::unique_ptr<etcd::SyncClient> _client;  // 带超时的测试客户端，用于核对实际注册记录。
};

TEST_F(UserServerTest, PortConflictDoesNotRegisterAndBuilderCanRetry) {
    UserServerBuilder incomplete;
    EXPECT_THROW(incomplete.build(), std::invalid_argument);
    PortReservation reserved;
    auto builder = std::make_unique<UserServerBuilder>(configuredBuilder(reserved.port()));
    EXPECT_THROW(builder->build(), std::runtime_error);
    const auto before = _client->ls("/" + _serviceName + "/");
    ASSERT_TRUE(before.is_ok());
    EXPECT_TRUE(before.keys().empty());
    reserved.release();
    auto server = builder->build();
    ASSERT_NE(server, nullptr);
    EXPECT_TRUE(waitForNodeCount(1));
    server.reset();
    builder.reset();
    EXPECT_TRUE(waitForNodeCount(0));
}

TEST_F(UserServerTest, BuildsListeningRpcAndKeepsRegistrationWhileBuilderIsAlive) {
    PortReservation reserved;
    const int port = reserved.port();
    reserved.release();
    auto builder = std::make_unique<UserServerBuilder>(configuredBuilder(port));
    auto server = builder->build();
    ASSERT_NE(server, nullptr);
    const auto nodes = _client->ls("/" + _serviceName + "/");
    ASSERT_TRUE(nodes.is_ok());
    ASSERT_EQ(nodes.values().size(), 1U);
    EXPECT_GT(nodes.value(0).lease(), 0);
    const auto address = nodes.value(0).as_string();
    EXPECT_EQ(address, "127.0.0.1:" + std::to_string(port));

    brpc::Channel channel;
    brpc::ChannelOptions options;
    options.timeout_ms = 5000;
    options.max_retry = 0;
    ASSERT_EQ(channel.Init(address.c_str(), &options), 0);
    rpc::UserService_Stub stub(&channel);
    brpc::Controller controller;
    const auto user = makeUser();
    rpc::UserRegisterRequest registration;
    registration.set_request_id("server-register");
    registration.set_nickname(user._nickname);
    registration.set_password("server-test-password");
    registration.set_email(user._email);
    rpc::UserRegisterResponse registrationResponse;
    stub.UserRegister(&controller, &registration, &registrationResponse, nullptr);
    ASSERT_FALSE(controller.Failed()) << controller.ErrorText();
    ASSERT_EQ(registrationResponse.error_code(), 0);
    auto users = std::make_shared<UserData>(_database, _redis);
    const auto stored = users->getUserByNickname(user._nickname);
    ASSERT_TRUE(stored);
    _userIds.push_back(stored->_userId);
    _keys.push_back("user:" + stored->_userId);

    controller.Reset();
    rpc::PasswdLoginRequest login;
    login.set_username(user._nickname);
    login.set_password(registration.password());
    rpc::PasswdLoginResponse loginResponse;
    stub.PasswdLogin(&controller, &login, &loginResponse, nullptr);
    ASSERT_FALSE(controller.Failed()) << controller.ErrorText();
    ASSERT_EQ(loginResponse.error_code(), 0);
    const auto sessionId = loginResponse.result().session_id();
    ASSERT_FALSE(sessionId.empty());
    _sessionIds.push_back(sessionId);
    _keys.push_back("session:" + sessionId);

    controller.Reset();
    rpc::IsSessionValidRequest session;
    session.set_session_id(sessionId);
    rpc::IsSessionValidResponse sessionResponse;
    stub.IsSessionValid(&controller, &session, &sessionResponse, nullptr);
    ASSERT_FALSE(controller.Failed()) << controller.ErrorText();
    EXPECT_EQ(sessionResponse.error_code(), 0);
    EXPECT_TRUE(sessionResponse.is_valid());
    EXPECT_EQ(sessionResponse.user_id(), stored->_userId);

    controller.Reset();
    rpc::GetUserInfoRequest profile;
    profile.set_session_id(sessionId);
    rpc::GetUserInfoResponse profileResponse;
    stub.GetUserInfo(&controller, &profile, &profileResponse, nullptr);
    ASSERT_FALSE(controller.Failed()) << controller.ErrorText();
    EXPECT_EQ(profileResponse.error_code(), 0);
    EXPECT_EQ(profileResponse.result().user_info().email(), user._email);

    // 服务运行期间触发通知节点上线、下线事件，验证移交给 UserServer 的监控持续工作。
    const auto notifyKey = "/" + _notifyName + "/node";
    const auto notifyLease = _client->leasegrant(10);
    ASSERT_TRUE(notifyLease.is_ok());
    ASSERT_TRUE(_client->put(notifyKey, "127.0.0.1:9009", notifyLease.value().lease()).is_ok());
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_TRUE(_client->rm(notifyKey).is_ok());
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    // 跨过脚手架初始 3 秒 TTL，确认构建器持有的 Provider 持续续租。
    std::this_thread::sleep_for(std::chrono::seconds(4));
    const auto renewed = _client->ls("/" + _serviceName + "/");
    ASSERT_TRUE(renewed.is_ok());
    EXPECT_EQ(renewed.values().size(), 1U);

    controller.Reset();
    rpc::LogoutRequest logout;
    logout.set_session_id(sessionId);
    rpc::LogoutResponse logoutResponse;
    stub.Logout(&controller, &logout, &logoutResponse, nullptr);
    ASSERT_FALSE(controller.Failed()) << controller.ErrorText();
    EXPECT_EQ(logoutResponse.error_code(), 0);
    server.reset();
    builder.reset();
    EXPECT_TRUE(waitForNodeCount(0));
}

TEST_F(UserServerTest, MultipleInstancesKeepIndependentRegistrationLeases) {
    PortReservation firstPort;
    PortReservation secondPort;
    const int firstNumber = firstPort.port();
    const int secondNumber = secondPort.port();
    firstPort.release();
    secondPort.release();
    auto firstBuilder = std::make_unique<UserServerBuilder>(configuredBuilder(firstNumber));
    auto secondBuilder = std::make_unique<UserServerBuilder>(configuredBuilder(secondNumber));
    auto first = firstBuilder->build();
    auto second = secondBuilder->build();
    auto nodes = _client->ls("/" + _serviceName + "/");
    ASSERT_TRUE(nodes.is_ok());
    ASSERT_EQ(nodes.values().size(), 2U);
    first.reset();
    firstBuilder.reset();
    ASSERT_TRUE(waitForNodeCount(1));
    nodes = _client->ls("/" + _serviceName + "/");
    ASSERT_TRUE(nodes.is_ok());
    ASSERT_EQ(nodes.values().size(), 1U);
    EXPECT_EQ(nodes.value(0).as_string(), "127.0.0.1:" + std::to_string(secondNumber));
    second.reset();
    secondBuilder.reset();
    EXPECT_TRUE(waitForNodeCount(0));
}

}  // namespace
}  // namespace userService::test
