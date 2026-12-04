#include <atomic>
#include <thread>
#include <vector>

#include <odb/database.hxx>
#include <odb/transaction.hxx>

#include "sessionData.h"
#include "sessionEntity-odb.hxx"
#include "sessionManager.h"
#include "testSupport.h"
#include "userData.h"
#include "userEntity-odb.hxx"

namespace userService::test {
namespace {

using chat2Data::ErrorCode;

class SessionManagerTest : public DataTest {
protected:
    void SetUp() override {
        DataTest::SetUp();
        _data = std::make_shared<SessionData>(_database, _redis);
        _users = std::make_shared<UserData>(_database, _redis);
        _manager = std::make_shared<SessionManager>(_data, _users);
    }
    UserInfo makeOnlineUser() {
        auto user = makeUser();
        user._status = UserStatus::ONLINE;
        _users->saveUser(user);
        return user;
    }
    std::string create(const std::string& userId) {
        const auto id = _manager->createSession(userId);
        _sessionIds.push_back(id);
        _keys.push_back("session:" + id);
        return id;
    }
    std::shared_ptr<UserData> _users;  // 用于检测会话所属用户在线状态的真实用户数据层。
    std::shared_ptr<SessionData> _data;  // 本用例的真实数据层对象。
    std::shared_ptr<SessionManager> _manager;  // 待测会话管理器。
};

// 验证依赖为空及业务参数为空均报告项目异常。
TEST_F(SessionManagerTest, RejectsNullDependencyAndEmptyArguments) {
    expectError([&] { SessionManager manager(nullptr, _users); }, ErrorCode::USER_INVALID_ARGUMENT);
    expectError([&] { SessionManager manager(_data, nullptr); }, ErrorCode::USER_INVALID_ARGUMENT);
    expectError([&] { _manager->createSession(""); }, ErrorCode::USER_INVALID_ARGUMENT);
    expectError([&] { _manager->isSessionValid(""); }, ErrorCode::USER_INVALID_ARGUMENT);
    expectError([&] { _manager->getUserId(""); }, ErrorCode::USER_INVALID_ARGUMENT);
    expectError([&] { _manager->deleteSession(""); }, ErrorCode::USER_INVALID_ARGUMENT);
}

// 验证创建只写 DB，首次读取回填三天 Hash，命中时不延长 TTL。
TEST_F(SessionManagerTest, CreatesDatabaseSessionAndFillsCacheOnRead) {
    const auto user = makeOnlineUser();
    const auto id = create(user._userId);
    EXPECT_EQ(id.size(), 18);
    ASSERT_TRUE(_data->getSessionById(id));
    EXPECT_EQ(_redis->exists("session:" + id), 0);
    EXPECT_EQ(_manager->getUserId(id), user._userId);
    EXPECT_EQ(_redis->type("session:" + id), "hash");
    EXPECT_EQ(_redis->hlen("session:" + id), 2);
    EXPECT_GT(_redis->ttl("session:" + id), 259190);
    EXPECT_LE(_redis->ttl("session:" + id), 259200);
    ASSERT_TRUE(_redis->expire("session:" + id, 20));
    EXPECT_TRUE(_manager->isSessionValid(id));
    EXPECT_LE(_redis->ttl("session:" + id), 20);
}

// 验证命中会话缓存时不访问 MySQL。
TEST_F(SessionManagerTest, CacheHitWorksWithoutMysql) {
    const auto session = makeSession(makeOnlineUser()._userId);
    _data->updateSessionCache(session);
    SessionManager manager(
        std::make_shared<SessionData>(biteodb::DBFactory::mysql(badMysqlSettings()), _redis),
        _users);
    EXPECT_EQ(manager.getUserId(session._sessionId), session._userId);
    _data->deleteSessionFromCache(session._sessionId);
    expectError([&] { manager.getUserId(session._sessionId); }, ErrorCode::USER_MYSQL_ERROR);
}

// 验证不存在的会话不生成缓存，获取用户 ID 时给出明确会话错误。
TEST_F(SessionManagerTest, MissingSessionRemainsMissing) {
    const auto session = makeSession(makeOnlineUser()._userId);
    EXPECT_FALSE(_manager->isSessionValid(session._sessionId));
    expectError([&] { _manager->getUserId(session._sessionId); }, ErrorCode::USER_SESSION_INVALID);
    EXPECT_EQ(_redis->exists("session:" + session._sessionId), 0);
}

// 验证退出清理 DB 和缓存，重复删除与孤立缓存也可清理。
TEST_F(SessionManagerTest, DeleteIsIdempotentAndClearsOrphanedCache) {
    const auto id = create(makeOnlineUser()._userId);
    ASSERT_TRUE(_manager->isSessionValid(id));
    EXPECT_TRUE(_manager->deleteSession(id));
    EXPECT_FALSE(_data->getSessionById(id));
    EXPECT_FALSE(_data->getSessionByIdFromCache(id));
    EXPECT_FALSE(_manager->deleteSession(id));
    const auto orphan = makeSession(makeOnlineUser()._userId);
    _data->updateSessionCache(orphan);
    EXPECT_FALSE(_manager->deleteSession(orphan._sessionId));
    EXPECT_FALSE(_data->getSessionByIdFromCache(orphan._sessionId));
}

// 验证先删 DB，DB 失败时保留缓存；DB 成功而 Redis 失败时报告部分提交。
TEST_F(SessionManagerTest, ReportsDatabaseAndInvalidationFailuresSeparately) {
    const auto id = create(makeOnlineUser()._userId);
    ASSERT_TRUE(_manager->isSessionValid(id));
    SessionManager badMysql(
        std::make_shared<SessionData>(biteodb::DBFactory::mysql(badMysqlSettings()), _redis),
        _users);
    expectError([&] { badMysql.deleteSession(id); }, ErrorCode::USER_MYSQL_ERROR);
    EXPECT_TRUE(_data->getSessionById(id));
    EXPECT_TRUE(_data->getSessionByIdFromCache(id));
    SessionManager badRedis(
        std::make_shared<SessionData>(_database, biteredis::RedisFactory::create(badRedisSettings())),
        _users);
    expectError([&] { badRedis.deleteSession(id); }, ErrorCode::USER_CACHE_INVALIDATION_ERROR);
    EXPECT_FALSE(_data->getSessionById(id));
    EXPECT_TRUE(_data->getSessionByIdFromCache(id));
    EXPECT_FALSE(_manager->deleteSession(id));
    EXPECT_FALSE(_data->getSessionByIdFromCache(id));
}

// 验证用户简化后的创建流程仅写 MySQL，Redis 不可用时仍可保存新的会话。
TEST_F(SessionManagerTest, CreationWritesOnlyMysqlWhenRedisIsUnavailable) {
    const auto user = makeOnlineUser();
    SessionManager badRedis(
        std::make_shared<SessionData>(_database, biteredis::RedisFactory::create(badRedisSettings())),
        _users);
    const auto id = badRedis.createSession(user._userId);
    _sessionIds.push_back(id);
    _keys.push_back("session:" + id);
    const auto session = _data->getSessionById(id);
    ASSERT_TRUE(session);
    EXPECT_EQ(session->_userId, user._userId);
    EXPECT_EQ(_redis->exists("session:" + id), 0);
}

// 验证同一用户的其他设备会话在单设备退出后继续有效。
TEST_F(SessionManagerTest, DeletingOneDevicePreservesOtherSessions) {
    const auto userId = makeOnlineUser()._userId;
    const auto first = create(userId);
    const auto second = create(userId);
    EXPECT_NE(first, second);
    EXPECT_TRUE(_manager->deleteSession(first));
    EXPECT_FALSE(_manager->isSessionValid(first));
    EXPECT_EQ(_manager->getUserId(second), userId);
}

// 验证同管理器的并发读取回填不会在退出完成后重新写回旧会话。
TEST_F(SessionManagerTest, ConcurrentReadAndLogoutDoNotResurrectSession) {
    const auto id = create(makeOnlineUser()._userId);
    std::atomic<bool> start{false};
    std::atomic<int> errors{0};
    std::vector<std::thread> readers;
    for (int index = 0; index < 4; ++index) {
        readers.emplace_back([&] {
            while (!start.load()) {
                std::this_thread::yield();
            }
            try {
                for (int count = 0; count < 10; ++count) {
                    _manager->isSessionValid(id);
                }
            } catch (...) {
                ++errors;
            }
        });
    }
    start = true;
    EXPECT_TRUE(_manager->deleteSession(id));
    for (auto& reader : readers) {
        reader.join();
    }
    EXPECT_EQ(errors.load(), 0);
    EXPECT_FALSE(_manager->isSessionValid(id));
    EXPECT_FALSE(_data->getSessionByIdFromCache(id));
}

// 验证会话存在仍需检测用户存在及 ONLINE 状态，正常回源会回填一小时用户缓存。
TEST_F(SessionManagerTest, SessionValidityRequiresAnExistingOnlineUser) {
    const auto missingUser = makeUser();
    const auto missingOwnerSession = create(missingUser._userId);
    EXPECT_FALSE(_manager->isSessionValid(missingOwnerSession));
    auto offlineUser = makeUser();
    _users->saveUser(offlineUser);
    const auto offlineSession = create(offlineUser._userId);
    EXPECT_FALSE(_manager->isSessionValid(offlineSession));
    EXPECT_EQ(_users->getUserByIdFromCache(offlineUser._userId)->_status, UserStatus::OFFLINE);
    const auto onlineUser = makeOnlineUser();
    const auto onlineSession = create(onlineUser._userId);
    EXPECT_TRUE(_manager->isSessionValid(onlineSession));
    EXPECT_GT(_redis->ttl("user:" + onlineUser._userId), 3590);
    EXPECT_LE(_redis->ttl("user:" + onlineUser._userId), 3600);
}

// 验证会话缓存仍存在时，用户离线及用户缓存失效后必须拒绝该会话。
TEST_F(SessionManagerTest, OfflineUserInvalidatesAnOtherwiseExistingSession) {
    const auto user = makeOnlineUser();
    const auto sessionId = create(user._userId);
    ASSERT_TRUE(_manager->isSessionValid(sessionId));
    auto entity = loadUser(user._userId);
    ASSERT_TRUE(entity);
    entity->setStatus(UserStatus::OFFLINE);
    {
        odb::transaction transaction(_database->begin());
        _database->update(*entity);
        transaction.commit();
    }
    _users->deleteUserCache(user);
    EXPECT_TRUE(_data->getSessionByIdFromCache(sessionId));
    EXPECT_FALSE(_manager->isSessionValid(sessionId));
}

// 验证用户和会话均命中缓存时不访问 MySQL，不续期，并正确处理缓存中的离线状态和损坏记录。
TEST_F(SessionManagerTest, ValidityReadsUserCacheWithoutMysqlOrSlidingTtl) {
    auto user = makeOnlineUser();
    const auto sessionId = create(user._userId);
    ASSERT_TRUE(_manager->isSessionValid(sessionId));
    SessionManager cached(std::make_shared<SessionData>(biteodb::DBFactory::mysql(badMysqlSettings()), _redis),
                          std::make_shared<UserData>(biteodb::DBFactory::mysql(badMysqlSettings()), _redis));
    ASSERT_TRUE(_redis->expire("session:" + sessionId, 20));
    ASSERT_TRUE(_redis->expire("user:" + user._userId, 20));
    EXPECT_TRUE(cached.isSessionValid(sessionId));
    EXPECT_LE(_redis->ttl("session:" + sessionId), 20);
    EXPECT_LE(_redis->ttl("user:" + user._userId), 20);
    user._status = UserStatus::OFFLINE;
    _users->updateUserCache(user);
    EXPECT_FALSE(cached.isSessionValid(sessionId));
    _redis->hset("user:" + user._userId, "status", "invalid-json");
    expectError([&] { cached.isSessionValid(sessionId); }, ErrorCode::USER_CACHE_FORMAT_ERROR);
}

// 验证用户信息查询的后端故障继续向上传播，不能把故障当成普通的离线或不存在。
TEST_F(SessionManagerTest, ValidityPropagatesUserBackendFailures) {
    const auto user = makeOnlineUser();
    const auto sessionId = create(user._userId);
    SessionManager badMysql(_data, std::make_shared<UserData>(biteodb::DBFactory::mysql(badMysqlSettings()), _redis));
    expectError([&] { badMysql.isSessionValid(sessionId); }, ErrorCode::USER_MYSQL_ERROR);
    SessionManager badRedis(
        _data,
        std::make_shared<UserData>(_database, biteredis::RedisFactory::create(badRedisSettings())));
    expectError([&] { badRedis.isSessionValid(sessionId); }, ErrorCode::USER_REDIS_ERROR);
}

}  // namespace
}  // namespace userService::test
