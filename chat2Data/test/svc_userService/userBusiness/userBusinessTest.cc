#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <future>
#include <set>
#include <stdexcept>
#include <thread>
#include <vector>

#include <bite_scaffold/rpc.h>
#include <bite_scaffold/util.h>
#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gflags/gflags.h>
#include <odb/database.hxx>
#include <odb/transaction.hxx>

#include "dbService.pb.h"
#include "notifyRpcTestServer.h"
#include "sessionData.h"
#include "sessionEntity-odb.hxx"
#include "sessionManager.h"
#include "testSupport.h"
#include "userBusiness.h"
#include "userData.h"
#include "userEntity-odb.hxx"
#include "verifyCodeData.h"

namespace userService::test {
namespace {

using chat2Data::ErrorCode;

// 模拟数据库清理响应，验证用户退出时的请求归属与失败重试顺序。
class LogoutDatabaseService : public chat2Data::DatabaseService::DatabaseService {
public:
    /** @brief 设置后续清理结果；操作与请求记录共用互斥锁。 */
    void setResult(ErrorCode code) {
        std::lock_guard<std::mutex> lock(_mutex);
        _code = code;
    }
    /** @brief 返回已收到的用户 ID 副本，用于验证重复退出没有再次发送清理请求。 */
    std::vector<std::string> users() {
        std::lock_guard<std::mutex> lock(_mutex);
        return _users;
    }
    /** @brief 记录用户清理请求，按测试设置返回错误码并完成回调，不访问实际数据库服务。 */
    void DeleteUserAllConn(google::protobuf::RpcController*,
        const chat2Data::DatabaseService::DeleteUserAllConnRequest* request,
        chat2Data::DatabaseService::DeleteUserAllConnResponse* response,
        google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        std::lock_guard<std::mutex> lock(_mutex);
        _users.push_back(request->user_id());
        response->set_request_id(request->request_id());
        response->set_error_code(static_cast<int>(_code));
    }
private:
    std::mutex _mutex;  // 保护响应设置和收到的请求。
    ErrorCode _code = ErrorCode::SUCCESS;  // 本次要模拟的后端结果。
    std::vector<std::string> _users;  // 按顺序记录用户 ID。
};

class UserBusinessTest : public DataTest {
protected:
    /** @brief 缺少认证配置时明确跳过；配置存在后的连接或初始化故障继续报告失败。 */
    void SetUp() override {
        if (!std::getenv("CHAT2DATA_MYSQL_PASSWORD") || !std::getenv("CHAT2DATA_REDIS_PASSWORD")) {
            GTEST_SKIP() << "用户业务集成需要 CHAT2DATA_MYSQL_PASSWORD 和 CHAT2DATA_REDIS_PASSWORD";
        }
#if defined(__SANITIZE_ADDRESS__)
        gflags::SetCommandLineOptionWithMode("usercode_in_pthread", "true", gflags::SET_FLAGS_DEFAULT);
#endif
        DataTest::SetUp();
        _users = std::make_shared<UserData>(_database, _redis);
        _sessions = std::make_shared<SessionData>(_database, _redis);
        _manager = std::make_shared<SessionManager>(_sessions, _users);
        _verifyCodes = std::make_shared<VerifyCodeData>(_redis);
        _notifyRpc = NotifyRpcTestServer::instance();
        _notifyRpc->reset();
        _channels = _notifyRpc->channels();
        _business = std::make_unique<UserBusiness>(_manager, _users, _verifyCodes, _channels);
    }
    UserInfo registerUser(const std::string& password = "correct-password") {
        auto user = makeUser();
        user._userId = _business->registerUser(user._nickname, password, user._email);
        trackUser(user);
        return user;
    }
    void trackUser(const UserInfo& user) {
        _userIds.push_back(user._userId);
        _keys.insert(_keys.end(), {"user:" + user._userId, "user:nickname:" + user._nickname,
                                   "user:email:" + user._email});
    }
    std::string login(const std::string& name, const std::string& password = "correct-password") {
        const auto id = _business->passwordLogin(name, password);
        _sessionIds.push_back(id);
        _keys.push_back("session:" + id);
        return id;
    }
    std::string generateCode(const std::string& email) {
        const auto codeId = _business->getVerifyCode(email);
        _keys.push_back("verifyCode:" + codeId);
        return codeId;
    }
    std::string codeLogin(const std::string& email, const std::string& code, const std::string& codeId) {
        const auto sessionId = _business->verifyCodeLogin(email, code, codeId);
        _sessionIds.push_back(sessionId);
        _keys.push_back("session:" + sessionId);
        return sessionId;
    }
    std::shared_ptr<VerifyCodeData> _verifyCodes;  // 本用例的验证码数据层及 Redis 句柄。
    std::shared_ptr<UserData> _users;  // 用于观察 DB 和 Redis 的真实用户数据层。
    std::shared_ptr<SessionData> _sessions;  // 用于观察会话持久化结果。
    std::shared_ptr<SessionManager> _manager;  // 业务对象共用的会话管理器。
    std::shared_ptr<NotifyRpcTestServer> _notifyRpc;  // 本机通知服务，只记录请求，不实际发信。
    std::shared_ptr<biterpc::SvcChannels> _channels;  // 指向本机通知服务的信道管理器。
    std::unique_ptr<UserBusiness> _business;  // 待测用户业务对象，使用真实 Redis 和本机通知 RPC。
};

// 验证核心依赖不可为空；不使用验证码时，对应依赖仍可不传入。
/** @brief 数据库清理失败时保留登录会话，成功重试才删除；重复退出不会再次清理。 */
TEST_F(UserBusinessTest, LogoutWaitsForDatabaseCleanupAndKeepsSessionOnFailure) {
    //1.准备真实用户会话和本机数据库清理 RPC，显式启用退出清理依赖
    const UserInfo user = registerUser();
    const std::string sessionId = login(user._nickname);
    std::unique_ptr<LogoutDatabaseService> service = std::make_unique<LogoutDatabaseService>();
    LogoutDatabaseService* borrowed = service.get();
    const std::shared_ptr<brpc::Server> server = biterpc::RpcServerFactory::create(0, service.release());
    ASSERT_TRUE(server);
    const std::shared_ptr<LogoutDatabaseService> recorder(server, borrowed);
    _channels->setWatch("DataBaseService");
    _channels->addNode("DataBaseService", "127.0.0.1:" + std::to_string(server->listen_address().port));
    UserBusiness business(_manager, _users, _verifyCodes, _channels, "NotifyService", "DataBaseService");
    //2.清理失败仍能通过原登录会话定位用户，允许下一次退出继续清理
    recorder->setResult(ErrorCode::DB_CLEANUP_ERROR);
    expectError([&] { business.logout(sessionId); }, ErrorCode::DB_CLEANUP_ERROR);
    EXPECT_EQ(_manager->getUserId(sessionId), user._userId);
    //3.清理成功后删除会话，重复退出不重复发送数据库请求
    recorder->setResult(ErrorCode::SUCCESS);
    business.logout(sessionId);
    business.logout(sessionId);
    const std::vector<std::string> users = recorder->users();
    ASSERT_EQ(users.size(), 2U);
    EXPECT_EQ(users[0], user._userId);
    EXPECT_EQ(users[1], user._userId);
    server->Stop(0);
    server->Join();
}

TEST_F(UserBusinessTest, RequiresOnlyCurrentBusinessDependencies) {
    expectError([&] { UserBusiness business(nullptr, _users); }, ErrorCode::USER_INVALID_ARGUMENT);
    expectError([&] { UserBusiness business(_manager, nullptr); }, ErrorCode::USER_INVALID_ARGUMENT);
    EXPECT_NO_THROW(UserBusiness(_manager, _users));
}

// 验证注册唯一性、bcrypt 持久化、立即回填离线用户缓存，且不创建登录会话。
TEST_F(UserBusinessTest, RegistersHashedPasswordAndChecksUniqueness) {
    auto candidate = makeUser();
    EXPECT_TRUE(_business->isNicknameUnique(candidate._nickname));
    EXPECT_TRUE(_business->isEmailUnique(candidate._email));
    candidate._userId = _business->registerUser(candidate._nickname, "correct-password", candidate._email);
    trackUser(candidate);
    EXPECT_EQ(_redis->exists("user:" + candidate._userId), 1);
    EXPECT_EQ(_redis->exists("user:nickname:" + candidate._nickname), 1);
    EXPECT_EQ(_redis->exists("user:email:" + candidate._email), 1);
    EXPECT_GT(_redis->ttl("user:" + candidate._userId), 3590);
    EXPECT_GT(_redis->ttl("user:nickname:" + candidate._nickname), 3590);
    EXPECT_GT(_redis->ttl("user:email:" + candidate._email), 3590);
    const auto stored = loadUser(candidate._userId);
    ASSERT_TRUE(stored);
    EXPECT_EQ(stored->getStatus(), UserStatus::OFFLINE);
    EXPECT_NE(stored->getPassword(), "correct-password");
    EXPECT_EQ(stored->getPassword().substr(0, 7), "$2b$12$");
    const auto cached = _users->getUserByIdFromCache(candidate._userId);
    ASSERT_TRUE(cached);
    EXPECT_EQ(cached->_status, UserStatus::OFFLINE);
    EXPECT_EQ(cached->_password, stored->getPassword());
    odb::transaction transaction(_database->begin());
    EXPECT_FALSE(_database->query_one<chat2Data::SessionEntity>(
        odb::query<chat2Data::SessionEntity>::userId == candidate._userId));
    transaction.commit();
    EXPECT_FALSE(_business->isNicknameUnique(candidate._nickname));
    EXPECT_FALSE(_business->isEmailUnique(candidate._email));
    expectError([&] { _business->registerUser(candidate._nickname, "password", "other@test.invalid"); },
                ErrorCode::USER_NICKNAME_EXISTS);
    expectError([&] { _business->registerUser("other-nickname", "password", candidate._email); },
                ErrorCode::USER_EMAIL_EXISTS);
}

// 验证昵称和邮箱密码登录、多设备状态，以及重复退出的幂等性。
TEST_F(UserBusinessTest, PasswordAndSessionLoginsSupportMultipleDevices) {
    const auto user = registerUser();
    const auto first = login(user._nickname);
    const auto second = login(user._email);
    EXPECT_NE(first, second);
    EXPECT_EQ(loadUser(user._userId)->getStatus(), UserStatus::ONLINE);
    EXPECT_NO_THROW(_business->sessionLogin(first));
    const auto info = _business->getUserInfo(first, user._userId);
    EXPECT_EQ(info._userId, user._userId);
    EXPECT_EQ(info._nickname, user._nickname);
    EXPECT_EQ(info._email, user._email);
    EXPECT_EQ(_sessions->getSessionById(first)->_userId, user._userId);
    _business->logout(first);
    expectError([&] { _business->sessionLogin(first); }, ErrorCode::USER_SESSION_INVALID);
    EXPECT_EQ(loadUser(user._userId)->getStatus(), UserStatus::ONLINE);
    EXPECT_NO_THROW(_business->sessionLogin(second));
    _business->logout(second);
    EXPECT_EQ(loadUser(user._userId)->getStatus(), UserStatus::OFFLINE);
    EXPECT_NO_THROW(_business->logout(second));
    EXPECT_FALSE(_sessions->getSessionByIdFromCache(second));
}

// 验证昵称优先级：同一个文本同时命中甲的昵称、乙的邮箱时，不因密码错误切换到乙。
TEST_F(UserBusinessTest, NicknameTakesPriorityOverMatchingEmail) {
    const auto emailOwner = registerUser("email-password");
    auto nicknameOwner = makeUser();
    nicknameOwner._nickname = emailOwner._email;
    nicknameOwner._userId = _business->registerUser(nicknameOwner._nickname, "nickname-password", nicknameOwner._email);
    trackUser(nicknameOwner);
    expectError([&] { _business->passwordLogin(emailOwner._email, "email-password"); },
                ErrorCode::USER_PASSWORD_MISMATCH);
    const auto sessionId = login(emailOwner._email, "nickname-password");
    EXPECT_EQ(_manager->getUserId(sessionId), nicknameOwner._userId);
}

// 验证错误密码与未知用户均不会创建会话。
TEST_F(UserBusinessTest, RejectsInvalidPasswordsBeforeLookingUpUsers) {
    const std::string username = makeUser()._nickname;
    const std::vector<std::string> passwords = {
        "", std::string(73, 'p'), std::string("a\0b", 3)
    };
    for (const std::string& password : passwords) {
        expectError([&] { _business->passwordLogin(username, password); }, ErrorCode::USER_INVALID_ARGUMENT);
    }
}

TEST_F(UserBusinessTest, WrongCredentialsCannotCreateSessions) {
    const auto user = registerUser();
    expectError([&] { _business->passwordLogin(user._nickname, "wrong-password"); },
                ErrorCode::USER_PASSWORD_MISMATCH);
    expectError([&] { _business->passwordLogin(makeUser()._nickname, "wrong-password"); },
                ErrorCode::USER_PASSWORD_MISMATCH);
    odb::transaction transaction(_database->begin());
    const auto sessions = _database->query<chat2Data::SessionEntity>(
        odb::query<chat2Data::SessionEntity>::userId == user._userId);
    EXPECT_TRUE(sessions.empty());
    transaction.commit();
    EXPECT_EQ(loadUser(user._userId)->getStatus(), UserStatus::OFFLINE);
}

// 验证个人信息不能跨用户读取；会话登录还必须验证对应用户存在。
TEST_F(UserBusinessTest, RejectsAccessToOtherUsersAndOrphanedSessions) {
    const auto user = registerUser();
    const auto id = login(user._nickname);
    expectError([&] { _business->getUserInfo(id, makeUser()._userId); }, ErrorCode::USER_ACCESS_DENIED);
    const auto orphan = makeSession(makeUser()._userId);
    _sessions->saveSession(orphan);
    expectError([&] { _business->getUserInfo(orphan._sessionId); }, ErrorCode::USER_NOT_FOUND);
    expectError([&] { _business->sessionLogin(orphan._sessionId); }, ErrorCode::USER_NOT_FOUND);
}

// 验证用户缓存只在未命中时回源，命中不续期，回填为三个一小时 Hash。
TEST_F(UserBusinessTest, UserCacheFollowsCacheAsideWithoutSlidingTtl) {
    const auto user = registerUser();
    EXPECT_FALSE(_business->isNicknameUnique(user._nickname));
    EXPECT_GT(_redis->ttl("user:" + user._userId), 3590);
    EXPECT_GT(_redis->ttl("user:nickname:" + user._nickname), 3590);
    EXPECT_GT(_redis->ttl("user:email:" + user._email), 3590);
    auto cachedUsers = std::make_shared<UserData>(biteodb::DBFactory::mysql(badMysqlSettings()), _redis);
    UserBusiness cached(_manager, cachedUsers);
    ASSERT_TRUE(_redis->expire("user:nickname:" + user._nickname, 20));
    EXPECT_FALSE(cached.isNicknameUnique(user._nickname));
    EXPECT_LE(_redis->ttl("user:nickname:" + user._nickname), 20);
    EXPECT_FALSE(cached.isEmailUnique(user._email));
    _redis->del("user:nickname:" + user._nickname);
    expectError([&] { cached.isNicknameUnique(user._nickname); }, ErrorCode::USER_MYSQL_ERROR);
}

// 验证用户与会话缓存损坏时不会被当成普通缓存未命中忽略。
TEST_F(UserBusinessTest, CorruptCacheAndBackendErrorsAreReported) {
    const auto user = registerUser();
    EXPECT_FALSE(_business->isNicknameUnique(user._nickname));
    _redis->hset("user:nickname:" + user._nickname, "password", "invalid-json");
    expectError([&] { _business->passwordLogin(user._nickname, "correct-password"); },
                ErrorCode::USER_CACHE_FORMAT_ERROR);
    auto badUsers = std::make_shared<UserData>(_database, biteredis::RedisFactory::create(badRedisSettings()));
    UserBusiness badRedis(_manager, badUsers);
    expectError([&] { badRedis.isEmailUnique(user._email); }, ErrorCode::USER_REDIS_ERROR);
    const auto session = makeSession(user._userId);
    _sessions->saveSession(session);
    _sessions->updateSessionCache(session);
    _redis->hset("session:" + session._sessionId, "userId", "invalid-json");
    expectError([&] { _business->sessionLogin(session._sessionId); }, ErrorCode::USER_CACHE_FORMAT_ERROR);
}

// 验证非法昵称、邮箱和会被 bcrypt 截断的密码在注册前被拒绝。
TEST_F(UserBusinessTest, RejectsInvalidRegistrationAndLoginArguments) {
    auto user = makeUser();
    const auto invalid = ErrorCode::USER_INVALID_ARGUMENT;
    expectError([&] { _business->isNicknameUnique(""); }, invalid);
    expectError([&] { _business->isEmailUnique(""); }, invalid);
    expectError([&] { _business->registerUser("", "password", user._email); }, invalid);
    expectError([&] { _business->registerUser("   ", "password", user._email); }, invalid);
    expectError([&] { _business->registerUser(std::string("bad\0name", 8), "password", user._email); }, invalid);
    expectError([&] { _business->registerUser(std::string("\xe4\xb8", 2), "password", user._email); }, invalid);
    expectError([&] { _business->registerUser(std::string(33, 'a'), "password", user._email); }, invalid);
    expectError([&] { _business->registerUser(user._nickname, "password", "missing-at"); }, invalid);
    expectError([&] { _business->registerUser(user._nickname, "", user._email); }, invalid);
    expectError([&] { _business->registerUser(user._nickname, std::string(73, 'x'), user._email); }, invalid);
    expectError([&] { _business->registerUser(user._nickname, std::string("one\0two", 7), user._email); }, invalid);
    expectError([&] { _business->passwordLogin("", "password"); }, invalid);
    expectError([&] { _business->sessionLogin(""); }, invalid);
    expectError([&] { _business->logout(""); }, invalid);
    expectError([&] { _business->getUserInfo("", ""); }, invalid);
    std::string userId;
    expectError([&] { _business->isSessionValid("", userId); }, invalid);
}

// 验证正常中文昵称可注册、查询和用于密码登录。
TEST_F(UserBusinessTest, AcceptsUtf8Nickname) {
    auto user = makeUser();
    user._nickname = u8"中文用户_" + user._userId;
    user._userId = _business->registerUser(user._nickname, "correct-password", user._email);
    trackUser(user);
    const auto id = login(user._nickname);
    EXPECT_EQ(_business->getUserInfo(id)._nickname, user._nickname);
}

// 验证两个并发注册由 MySQL 唯一约束兜底，只会持久化一个账号。
TEST_F(UserBusinessTest, ConcurrentRegistrationHasOneWinner) {
    const auto candidate = makeUser();
    std::array<std::string, 2> ids;
    std::atomic<int> rejected{0};
    std::atomic<int> unexpected{0};
    std::array<std::thread, 2> threads;
    for (std::size_t index = 0; index < threads.size(); ++index) {
        threads[index] = std::thread([&, index] {
            try {
                ids[index] = _business->registerUser(candidate._nickname, "correct-password", candidate._email);
            } catch (const chat2Data::Chat2DataException& error) {
                const auto code = error.getErrorCode();
                if (code == ErrorCode::USER_DUPLICATE_DATA || code == ErrorCode::USER_NICKNAME_EXISTS
                    || code == ErrorCode::USER_EMAIL_EXISTS) {
                    ++rejected;
                } else {
                    ++unexpected;
                }
            } catch (...) {
                ++unexpected;
            }
        });
    }
    int successes = 0;
    for (std::size_t index = 0; index < threads.size(); ++index) {
        threads[index].join();
        if (!ids[index].empty()) {
            auto user = candidate;
            user._userId = ids[index];
            trackUser(user);
            ++successes;
        }
    }
    EXPECT_EQ(successes, 1);
    EXPECT_EQ(rejected.load(), 1);
    EXPECT_EQ(unexpected.load(), 0);
}

// 验证保存入口可同步状态，DB/Redis 仍保持分离，并明确报告无用户、无效参数和连接失败。
TEST_F(UserBusinessTest, StatusAndCacheDataOperationsRemainIndependent) {
    const auto user = registerUser();
    UserData badRedis(_database, biteredis::RedisFactory::create(badRedisSettings()));
    badRedis.saveUser(user, true);
    EXPECT_EQ(badRedis.getUserById(user._userId)->_status, UserStatus::OFFLINE);
    const auto session = makeSession(user._userId);
    _sessions->saveSession(session);
    badRedis.saveUser(user, true);
    EXPECT_EQ(badRedis.getUserById(user._userId)->_status, UserStatus::ONLINE);
    expectError([&] { badRedis.deleteUserCache(user); }, ErrorCode::USER_REDIS_ERROR);
    _users->updateUserCache(*_users->getUserById(user._userId));
    UserData badMysql(biteodb::DBFactory::mysql(badMysqlSettings()), _redis);
    EXPECT_NO_THROW(badMysql.deleteUserCache(user));
    EXPECT_EQ(_redis->exists("user:" + user._userId), 0);
    EXPECT_EQ(_redis->exists("user:nickname:" + user._nickname), 0);
    EXPECT_EQ(_redis->exists("user:email:" + user._email), 0);
    expectError([&] { badMysql.saveUser(user, true); }, ErrorCode::USER_MYSQL_ERROR);
    expectError([&] { _users->saveUser(makeUser(), true); }, ErrorCode::USER_NOT_FOUND);
}

// 验证两个设备同时退出后，数据库状态为离线，两个会话均不可再次使用。
TEST_F(UserBusinessTest, ConcurrentDeviceLogoutsLeaveUserOffline) {
    const auto user = registerUser();
    const std::array<std::string, 2> ids{login(user._nickname), login(user._email)};
    std::atomic<int> errors{0};
    std::array<std::thread, 2> threads;
    for (std::size_t index = 0; index < threads.size(); ++index) {
        threads[index] = std::thread([&, index] {
            try {
                _business->logout(ids[index]);
            } catch (...) {
                ++errors;
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    EXPECT_EQ(errors.load(), 0);
    EXPECT_EQ(loadUser(user._userId)->getStatus(), UserStatus::OFFLINE);
    for (const auto& id : ids) {
        EXPECT_FALSE(_manager->isSessionValid(id));
        EXPECT_FALSE(_sessions->getSessionByIdFromCache(id));
    }
}

// 通过注册和登录验证相同密码使用不同盐值，正确、错误密码仍可被区分。
TEST_F(UserBusinessTest, RegistrationsUseDistinctSaltsAndCheckPasswords) {
    const auto first = registerUser("same-password");
    const auto second = registerUser("same-password");
    const auto firstHash = loadUser(first._userId)->getPassword();
    const auto secondHash = loadUser(second._userId)->getPassword();
    EXPECT_EQ(firstHash.size(), 60);
    EXPECT_EQ(firstHash.substr(0, 7), "$2b$12$");
    EXPECT_NE(firstHash.substr(7, 22), secondHash.substr(7, 22));
    const auto sessionId = login(first._nickname, "same-password");
    EXPECT_EQ(_business->getUserInfo(sessionId)._userId, first._userId);
    expectError([&] { _business->passwordLogin(first._nickname, "wrong-password"); },
                ErrorCode::USER_PASSWORD_MISMATCH);
}

// 通过业务接口验证 72 字节密码可使用，超长/NUL 输入和损坏的存储哈希被拒绝。
TEST_F(UserBusinessTest, PasswordBoundaryAndMalformedStoredHashAreHandled) {
    const std::string password(72, 'x');
    const auto user = registerUser(password);
    const auto sessionId = login(user._nickname, password);
    EXPECT_EQ(_business->getUserInfo(sessionId)._userId, user._userId);
    expectError([&] { _business->passwordLogin(user._nickname, ""); }, ErrorCode::USER_INVALID_ARGUMENT);
    expectError([&] { _business->passwordLogin(user._nickname, std::string(73, 'x')); },
                ErrorCode::USER_INVALID_ARGUMENT);
    expectError([&] { _business->passwordLogin(user._nickname, std::string("one\0two", 7)); },
                ErrorCode::USER_INVALID_ARGUMENT);
    auto corrupted = makeUser();
    corrupted._password = "plaintext";
    _users->saveUser(corrupted);
    expectError([&] { _business->passwordLogin(corrupted._nickname, "password"); },
                ErrorCode::USER_PASSWORD_HASH_ERROR);
}

// 通过并发注册和登录验证线程间的随机引擎及 crypt 缓冲区独立，清理记录在主线程统一登记。
TEST_F(UserBusinessTest, ConcurrentPasswordOperationsHaveIndependentState) {
    std::array<UserInfo, 4> users;
    std::array<std::string, 4> sessionIds;
    std::array<std::future<std::string>, 4> workers;
    for (auto& user : users) {
        user = makeUser();
    }
    for (std::size_t index = 0; index < workers.size(); ++index) {
        workers[index] = std::async(std::launch::async, [&, index] {
            auto& user = users[index];
            user._userId = _business->registerUser(user._nickname, "parallel-password", user._email);
            sessionIds[index] = _business->passwordLogin(user._nickname, "parallel-password");
            return _users->getUserById(user._userId)->_password;
        });
    }
    std::set<std::string> hashes;
    for (std::size_t index = 0; index < workers.size(); ++index) {
        try {
            hashes.insert(workers[index].get());
        } catch (const std::exception& error) {
            ADD_FAILURE() << error.what();
        }
        trackUser(users[index]);
        if (!sessionIds[index].empty()) {
            _sessionIds.push_back(sessionIds[index]);
            _keys.push_back("session:" + sessionIds[index]);
            EXPECT_EQ(_manager->getUserId(sessionIds[index]), users[index]._userId);
        }
    }
    EXPECT_EQ(hashes.size(), workers.size());
}

// 验证数字码工具提供固定长度纯数字字符串，旧无参接口继续满足服务实例标识的格式要求。
TEST(RandomCodeTest, SupportsNumericLengthAndLegacyInstanceIdentifiers) {
    for (const std::size_t length : {std::size_t{1}, std::size_t{6}, std::size_t{12}}) {
        for (int count = 0; count < 32; ++count) {
            const auto code = biteutil::Random::code(length);
            EXPECT_EQ(code.size(), length);
            EXPECT_TRUE(std::all_of(code.begin(), code.end(), [](char digit) {
                return digit >= '0' && digit <= '9';
            }));
        }
    }
    EXPECT_THROW(biteutil::Random::code(0), std::invalid_argument);
    const auto instanceId = biteutil::Random::code();
    EXPECT_EQ(instanceId.size(), 32);
    EXPECT_EQ(instanceId.find_first_not_of("0123456789abcdef"), std::string::npos);
}

// 验证生成流程包含 UUID、六位数字、邮箱绑定、秒级创建时间、初始使用状态及五分钟 TTL。
TEST_F(UserBusinessTest, GeneratesSixDigitCodeAndStoresCompleteRecord) {
    const auto email = makeCode()._email;
    const auto before = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto codeId = generateCode(email);
    const auto code = _verifyCodes->getVerifyCodeById(codeId);
    ASSERT_TRUE(code);
    EXPECT_EQ(codeId.size(), 18);
    EXPECT_EQ(codeId[4], '_');
    EXPECT_EQ(codeId[13], '_');
    EXPECT_EQ(code->_codeId, codeId);
    EXPECT_EQ(code->_code.size(), 6);
    EXPECT_EQ(code->_code.find_first_not_of("0123456789"), std::string::npos);
    EXPECT_EQ(code->_email, email);
    EXPECT_GE(code->_createdAt, before);
    const auto after = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    EXPECT_LE(code->_createdAt, after);
    EXPECT_GT(_redis->ttl("verifyCode:" + codeId), 290);
    EXPECT_LE(_redis->ttl("verifyCode:" + codeId), 300);
    const auto requests = _notifyRpc->requests();
    ASSERT_EQ(requests.size(), 1U);
    EXPECT_EQ(requests[0].request_id(), codeId);
    EXPECT_EQ(requests[0].email(), code->_email);
    EXPECT_EQ(requests[0].code(), code->_code);
}

// 验证生成前拒绝非法邮箱，以及未注入验证码数据层的调用。
TEST_F(UserBusinessTest, CodeGenerationRejectsInvalidEmailAndMissingDependency) {
    for (const auto& email : {"", "missing-at", "name@", "@host.invalid", "name @host.invalid"}) {
        expectError([&] { _business->getVerifyCode(email); }, ErrorCode::USER_INVALID_ARGUMENT);
    }
    UserBusiness missing(_manager, _users);
    expectError([&] { missing.getVerifyCode("user@test.invalid"); }, ErrorCode::USER_INVALID_ARGUMENT);
    UserBusiness missingChannels(_manager, _users, _verifyCodes);
    expectError([&] { missingChannels.getVerifyCode("user@test.invalid"); }, ErrorCode::USER_INVALID_ARGUMENT);
    EXPECT_TRUE(_notifyRpc->requests().empty());
}

TEST_F(UserBusinessTest, CodeGenerationRejectsUnavailableNotifyNodes) {
    auto channels = std::make_shared<biterpc::SvcChannels>();
    channels->setWatch("NotifyService");
    UserBusiness business(_manager, _users, _verifyCodes, channels);
    expectError([&] { business.getVerifyCode("user@test.invalid"); }, ErrorCode::USER_BUSINESS_ERROR);
    EXPECT_TRUE(_notifyRpc->requests().empty());
}

TEST_F(UserBusinessTest, CodeGenerationUsesConfiguredNotifyServiceName) {
    const std::string serviceName = "customNotifyService";
    UserBusiness business(_manager, _users, _verifyCodes, _notifyRpc->channels(serviceName), serviceName);
    const auto codeId = business.getVerifyCode(makeCode()._email);
    _keys.push_back("verifyCode:" + codeId);
    const auto requests = _notifyRpc->requests();
    ASSERT_EQ(requests.size(), 1U);
    EXPECT_EQ(requests[0].request_id(), codeId);
}

TEST_F(UserBusinessTest, CodeGenerationPropagatesNotifyRejectionAndKeepsCachedRecord) {
    for (const auto error : {ErrorCode::NOTIFY_WORKER_STOPPED, ErrorCode::NOTIFY_QUEUE_FULL}) {
        _notifyRpc->reset();
        _notifyRpc->setResponse(error);
        expectError([&] { _business->getVerifyCode("user@test.invalid"); }, error);
        const auto requests = _notifyRpc->requests();
        ASSERT_EQ(requests.size(), 1U);
        const auto& codeId = requests[0].request_id();
        _keys.push_back("verifyCode:" + codeId);
        const auto code = _verifyCodes->getVerifyCodeById(codeId);
        ASSERT_TRUE(code);
        EXPECT_EQ(code->_code, requests[0].code());
        EXPECT_GT(_redis->ttl("verifyCode:" + codeId), 290);
    }
}

TEST_F(UserBusinessTest, CodeGenerationReportsRpcFailureWithoutRetrying) {
    _notifyRpc->setResponse(ErrorCode::SUCCESS, true);
    expectError([&] { _business->getVerifyCode("user@test.invalid"); }, ErrorCode::USER_BUSINESS_ERROR);
    const auto requests = _notifyRpc->requests();
    ASSERT_EQ(requests.size(), 1U);
    const auto& codeId = requests[0].request_id();
    _keys.push_back("verifyCode:" + codeId);
    EXPECT_TRUE(_verifyCodes->getVerifyCodeById(codeId));
}

// 验证生成和保存验证码可以独立于 MySQL 工作，不要求在生成阶段查询用户表。
TEST_F(UserBusinessTest, CodeGenerationWorksWithoutMysql) {
    UserBusiness business(
        _manager,
        std::make_shared<UserData>(biteodb::DBFactory::mysql(badMysqlSettings()), _redis),
        _verifyCodes, _channels);
    const auto email = makeCode()._email;
    const auto codeId = business.getVerifyCode(email);
    _keys.push_back("verifyCode:" + codeId);
    ASSERT_TRUE(_verifyCodes->getVerifyCodeById(codeId));
    EXPECT_EQ(_verifyCodes->getVerifyCodeById(codeId)->_email, email);
}

// 验证保存失败会报告 Redis 异常，不能返回一个未保存成功的验证码 ID。
TEST_F(UserBusinessTest, CodeGenerationReportsRedisFailure) {
    UserBusiness business(
        _manager,
        _users,
        std::make_shared<VerifyCodeData>(biteredis::RedisFactory::create(badRedisSettings())), _channels);
    expectError([&] { business.getVerifyCode("user@test.invalid"); }, ErrorCode::USER_REDIS_ERROR);
    EXPECT_TRUE(_notifyRpc->requests().empty());
}

// 验证同一邮箱多次获取时每条记录都有独立 ID，已生成记录不会被覆盖。
TEST_F(UserBusinessTest, RepeatedCodeGenerationKeepsSeparateRecords) {
    const auto email = makeCode()._email;
    const auto first = generateCode(email);
    const auto original = _verifyCodes->getVerifyCodeById(first);
    ASSERT_TRUE(original);
    const auto second = generateCode(email);
    EXPECT_NE(first, second);
    ASSERT_TRUE(_verifyCodes->getVerifyCodeById(first));
    ASSERT_TRUE(_verifyCodes->getVerifyCodeById(second));
    EXPECT_EQ(_verifyCodes->getVerifyCodeById(first)->_code, original->_code);
}

// 验证同一业务对象并发生成数字码时无共享随机状态冲突，且每个 UUID 对应一条独立记录。
TEST_F(UserBusinessTest, ConcurrentCodeGenerationStoresIndependentRecords) {
    const auto email = makeCode()._email;
    std::array<std::future<std::string>, 8> workers;
    // launch::async 强制并发执行任务，避免 future.get() 才触发延迟任务而使测试变成串行调用。
    for (auto& worker : workers) {
        worker = std::async(std::launch::async, [&] { return _business->getVerifyCode(email); });
    }
    std::set<std::string> codeIds;
    for (auto& worker : workers) {
        const auto codeId = worker.get();
        _keys.push_back("verifyCode:" + codeId);
        codeIds.insert(codeId);
        const auto code = _verifyCodes->getVerifyCodeById(codeId);
        ASSERT_TRUE(code);
        EXPECT_EQ(code->_email, email);
        EXPECT_EQ(code->_code.size(), 6);
        EXPECT_EQ(code->_code.find_first_not_of("0123456789"), std::string::npos);
    }
    EXPECT_EQ(codeIds.size(), workers.size());
}

// 验证验证码登录创建会话并同步在线状态，消费后缓存已删除且不能再次登录。
TEST_F(UserBusinessTest, VerifyCodeLoginCreatesSessionAndConsumesCodeOnce) {
    const auto user = registerUser();
    const auto codeId = generateCode(user._email);
    const auto code = _verifyCodes->getVerifyCodeById(codeId);
    ASSERT_TRUE(code);
    const auto key = "verifyCode:" + codeId;
    const auto sessionId = codeLogin(user._email, code->_code, codeId);
    EXPECT_EQ(_manager->getUserId(sessionId), user._userId);
    EXPECT_EQ(_business->getUserInfo(sessionId)._email, user._email);
    EXPECT_EQ(loadUser(user._userId)->getStatus(), UserStatus::ONLINE);
    EXPECT_FALSE(_verifyCodes->getVerifyCodeById(codeId));
    EXPECT_EQ(_redis->exists(key), 0);
    expectError([&] { _business->verifyCodeLogin(user._email, code->_code, codeId); },
                ErrorCode::USER_VERIFY_CODE_INVALID);
}

// 验证邮箱或验证码正文不匹配时拒绝登录，原验证码仍保存在缓存中。
TEST_F(UserBusinessTest, VerifyCodeMismatchDoesNotConsumeRecord) {
    const auto user = registerUser();
    const auto codeId = generateCode(user._email);
    const auto code = _verifyCodes->getVerifyCodeById(codeId);
    ASSERT_TRUE(code);
    auto wrongCode = code->_code;
    wrongCode[0] = wrongCode[0] == '9' ? '0' : static_cast<char>(wrongCode[0] + 1);
    expectError([&] { _business->verifyCodeLogin(user._email, wrongCode, codeId); },
                ErrorCode::USER_VERIFY_CODE_INVALID);
    expectError([&] { _business->verifyCodeLogin("other@test.invalid", code->_code, codeId); },
                ErrorCode::USER_VERIFY_CODE_INVALID);
    EXPECT_TRUE(_verifyCodes->getVerifyCodeById(codeId));
    EXPECT_EQ(loadUser(user._userId)->getStatus(), UserStatus::OFFLINE);
}

// 验证缺失、已消费删除、Redis 过期、创建时间超时和未来时间的验证码均无法登录。
TEST_F(UserBusinessTest, VerifyCodeLoginRejectsMissingConsumedExpiredAndFutureRecords) {
    const auto user = registerUser();
    const auto missing = makeCode();
    expectError([&] { _business->verifyCodeLogin(user._email, "123456", missing._codeId); },
                ErrorCode::USER_VERIFY_CODE_INVALID);
    const auto consumedId = generateCode(user._email);
    const auto consumed = _verifyCodes->getVerifyCodeById(consumedId);
    ASSERT_TRUE(consumed);
    ASSERT_TRUE(_verifyCodes->deleteVerifyCode(consumedId));
    expectError([&] { _business->verifyCodeLogin(user._email, consumed->_code, consumedId); },
                ErrorCode::USER_VERIFY_CODE_INVALID);
    const auto expiredId = generateCode(user._email);
    const auto expired = _verifyCodes->getVerifyCodeById(expiredId);
    ASSERT_TRUE(expired);
    ASSERT_TRUE(_redis->pexpire("verifyCode:" + expiredId, 1));
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    expectError([&] { _business->verifyCodeLogin(user._email, expired->_code, expiredId); },
                ErrorCode::USER_VERIFY_CODE_INVALID);
    for (const int offset : {-301, 60}) {
        auto stale = makeCode();
        stale._email = user._email;
        stale._createdAt += offset;
        _verifyCodes->saveVerifyCode(stale);
        expectError([&] { _business->verifyCodeLogin(user._email, stale._code, stale._codeId); },
                    ErrorCode::USER_VERIFY_CODE_INVALID);
    }
}

// 验证未注册邮箱不能登录且不会消费验证码；非法参数和缺失依赖使用参数错误报告。
TEST_F(UserBusinessTest, VerifyCodeLoginRequiresValidArgumentsDependencyAndRegisteredUser) {
    const auto email = makeCode()._email;
    const auto codeId = generateCode(email);
    const auto code = _verifyCodes->getVerifyCodeById(codeId);
    ASSERT_TRUE(code);
    expectError([&] { _business->verifyCodeLogin(email, code->_code, codeId); }, ErrorCode::USER_NOT_FOUND);
    EXPECT_TRUE(_verifyCodes->getVerifyCodeById(codeId));
    for (const auto& value : {"", "12345", "1234567", "12a456"}) {
        expectError([&] { _business->verifyCodeLogin(email, value, codeId); }, ErrorCode::USER_INVALID_ARGUMENT);
    }
    expectError([&] { _business->verifyCodeLogin(email, code->_code, ""); }, ErrorCode::USER_INVALID_ARGUMENT);
    expectError([&] { _business->verifyCodeLogin("invalid-email", code->_code, codeId); },
                ErrorCode::USER_INVALID_ARGUMENT);
    UserBusiness missing(_manager, _users);
    expectError([&] { missing.verifyCodeLogin(email, code->_code, codeId); }, ErrorCode::USER_INVALID_ARGUMENT);
}

// 验证验证码和用户查询后端故障会报告对应错误，发生在消费前的错误不会使用验证码。
TEST_F(UserBusinessTest, VerifyCodeLoginReportsBackendFailuresBeforeConsumption) {
    const auto user = registerUser();
    const auto codeId = generateCode(user._email);
    const auto code = _verifyCodes->getVerifyCodeById(codeId);
    ASSERT_TRUE(code);
    UserBusiness badRedis(
        _manager,
        _users,
        std::make_shared<VerifyCodeData>(biteredis::RedisFactory::create(badRedisSettings())));
    expectError([&] { badRedis.verifyCodeLogin(user._email, code->_code, codeId); }, ErrorCode::USER_REDIS_ERROR);
    UserBusiness badMysql(
        _manager,
        std::make_shared<UserData>(biteodb::DBFactory::mysql(badMysqlSettings()), _redis),
        _verifyCodes);
    // 注册已回填邮箱缓存；这里主动制造未命中，验证查询 MySQL 失败发生在消费验证码之前。
    _redis->del("user:email:" + user._email);
    expectError([&] { badMysql.verifyCodeLogin(user._email, code->_code, codeId); }, ErrorCode::USER_MYSQL_ERROR);
    EXPECT_TRUE(_verifyCodes->getVerifyCodeById(codeId));
}

// 验证多个并发请求消费相同验证码时仅有一个能够创建登录会话。
TEST_F(UserBusinessTest, ConcurrentVerifyCodeLoginHasExactlyOneWinner) {
    const auto user = registerUser();
    const auto codeId = generateCode(user._email);
    const auto code = _verifyCodes->getVerifyCodeById(codeId);
    ASSERT_TRUE(code);
    std::array<std::future<std::string>, 8> workers;
    std::atomic<int> rejected{0};
    std::atomic<int> unexpected{0};
    for (auto& worker : workers) {
        worker = std::async(std::launch::async, [&]() -> std::string {
            try {
                return _business->verifyCodeLogin(user._email, code->_code, codeId);
            } catch (const chat2Data::Chat2DataException& error) {
                if (error.getErrorCode() == ErrorCode::USER_VERIFY_CODE_INVALID) {
                    ++rejected;
                } else {
                    ++unexpected;
                }
            } catch (...) {
                ++unexpected;
            }
            return "";
        });
    }
    int successes = 0;
    for (auto& worker : workers) {
        const auto sessionId = worker.get();
        if (!sessionId.empty()) {
            _sessionIds.push_back(sessionId);
            _keys.push_back("session:" + sessionId);
            EXPECT_EQ(_manager->getUserId(sessionId), user._userId);
            ++successes;
        }
    }
    EXPECT_EQ(successes, 1);
    EXPECT_EQ(rejected.load(), 7);
    EXPECT_EQ(unexpected.load(), 0);
    odb::transaction transaction(_database->begin());
    const auto sessions = _database->query<chat2Data::SessionEntity>(
        odb::query<chat2Data::SessionEntity>::userId == user._userId);
    EXPECT_EQ(sessions.size(), 1);
    transaction.commit();
}

// 验证消费后创建会话失败时仍维持一次性语义，需要重新获取验证码。
TEST_F(UserBusinessTest, SessionFailureDoesNotRestoreConsumedVerifyCode) {
    const auto user = registerUser();
    const auto codeId = generateCode(user._email);
    const auto code = _verifyCodes->getVerifyCodeById(codeId);
    ASSERT_TRUE(code);
    auto unavailableManager = std::make_shared<SessionManager>(
        std::make_shared<SessionData>(biteodb::DBFactory::mysql(badMysqlSettings()), _redis), _users);
    UserBusiness business(unavailableManager, _users, _verifyCodes);
    expectError([&] { business.verifyCodeLogin(user._email, code->_code, codeId); }, ErrorCode::USER_MYSQL_ERROR);
    EXPECT_FALSE(_verifyCodes->getVerifyCodeById(codeId));
    EXPECT_EQ(_redis->exists("verifyCode:" + codeId), 0);
    EXPECT_EQ(loadUser(user._userId)->getStatus(), UserStatus::OFFLINE);
}

// 验证前导零在保存、读取和登录校验的全过程中保留。
TEST_F(UserBusinessTest, VerifyCodeLoginPreservesLeadingZeros) {
    const auto user = registerUser();
    auto code = makeCode();
    code._email = user._email;
    code._code = "000123";
    _verifyCodes->saveVerifyCode(code);
    const auto sessionId = codeLogin(user._email, code._code, code._codeId);
    EXPECT_EQ(_manager->getUserId(sessionId), user._userId);
}

// 验证已有会话可恢复离线用户的在线状态，删除旧缓存，重复登录也不额外创建会话。
TEST_F(UserBusinessTest, SessionLoginRestoresOnlineWithoutCreatingAnotherSession) {
    const auto user = registerUser();
    const auto sessionId = _manager->createSession(user._userId);
    _sessionIds.push_back(sessionId);
    _keys.push_back("session:" + sessionId);
    EXPECT_FALSE(_manager->isSessionValid(sessionId));
    EXPECT_EQ(loadUser(user._userId)->getStatus(), UserStatus::OFFLINE);
    EXPECT_NO_THROW(_business->sessionLogin(sessionId));
    EXPECT_EQ(loadUser(user._userId)->getStatus(), UserStatus::ONLINE);
    EXPECT_EQ(_redis->exists("user:" + user._userId), 0);
    EXPECT_EQ(_redis->exists("user:nickname:" + user._nickname), 0);
    EXPECT_EQ(_redis->exists("user:email:" + user._email), 0);
    EXPECT_TRUE(_manager->isSessionValid(sessionId));
    EXPECT_NO_THROW(_business->sessionLogin(sessionId));
    odb::transaction transaction(_database->begin());
    const auto sessions = _database->query<chat2Data::SessionEntity>(
        odb::query<chat2Data::SessionEntity>::userId == user._userId);
    EXPECT_EQ(sessions.size(), 1);
    transaction.commit();
}

// 验证缓存命中后仍必须提交数据库状态；更新失败时保留原有会话以便恢复登录重试。
TEST_F(UserBusinessTest, SessionLoginUpdateFailurePreservesExistingSession) {
    const auto user = registerUser();
    const auto sessionId = _manager->createSession(user._userId);
    _sessionIds.push_back(sessionId);
    _keys.push_back("session:" + sessionId);
    EXPECT_FALSE(_manager->isSessionValid(sessionId));
    UserBusiness unavailable(
        _manager,
        std::make_shared<UserData>(biteodb::DBFactory::mysql(badMysqlSettings()), _redis));
    expectError([&] { unavailable.sessionLogin(sessionId); }, ErrorCode::USER_MYSQL_ERROR);
    EXPECT_TRUE(_sessions->getSessionById(sessionId));
    EXPECT_EQ(loadUser(user._userId)->getStatus(), UserStatus::OFFLINE);
    EXPECT_NO_THROW(_business->sessionLogin(sessionId));
    EXPECT_TRUE(_manager->isSessionValid(sessionId));
}

}  // namespace
}  // namespace userService::test
