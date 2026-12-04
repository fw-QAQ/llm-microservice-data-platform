#include <chrono>
#include <thread>

#include "sessionData.h"
#include "testSupport.h"

namespace userService::test {
namespace {

using SessionDataTest = DataTest;

// 数据类只保存外部注入的对象，空依赖属于组装错误。
TEST_F(SessionDataTest, RejectsNullInjectedDependencies) {
    expectError([&] { SessionData data(nullptr, _redis); }, chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    expectError([&] { SessionData data(_database, nullptr); }, chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    expectError([&] { SessionData data(nullptr, nullptr); }, chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
}

// 验证 Redis 不可连接时，MySQL 保存、查询、删除独立工作。
TEST_F(SessionDataTest, MysqlInterfacesWorkWithoutRedis) {
    SessionData data(_database, biteredis::RedisFactory::create(badRedisSettings()));
    const auto session = makeSession(makeUser()._userId);
    EXPECT_FALSE(data.getSessionById(session._sessionId));
    data.saveSession(session);
    const auto result = data.getSessionById(session._sessionId);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->_userId, session._userId);
    EXPECT_EQ(_redis->exists("session:" + session._sessionId), 0);
    EXPECT_TRUE(data.deleteSession(session._sessionId));
    EXPECT_FALSE(data.getSessionById(session._sessionId));
    EXPECT_FALSE(data.deleteSession(session._sessionId));
}

// 验证 MySQL 查询不读取缓存，也不回填缓存。
TEST_F(SessionDataTest, MysqlReadsIgnoreAndDoNotFillRedis) {
    SessionData data(_database, _redis);
    const auto session = makeSession(makeUser()._userId);
    data.saveSession(session);
    EXPECT_TRUE(data.getSessionById(session._sessionId));
    EXPECT_FALSE(data.getSessionByIdFromCache(session._sessionId));
    auto cached = session;
    cached._userId = "different-cached-user";
    data.updateSessionCache(cached);
    EXPECT_EQ(data.getSessionById(session._sessionId)->_userId, session._userId);
    EXPECT_EQ(data.getSessionByIdFromCache(session._sessionId)->_userId, cached._userId);
}

// 验证保存、删除 MySQL 记录都不自动失效 Redis。
TEST_F(SessionDataTest, MysqlWritesLeaveRedisUntouched) {
    SessionData data(_database, _redis);
    const auto session = makeSession(makeUser()._userId);
    data.updateSessionCache(session);
    data.saveSession(session);
    EXPECT_TRUE(data.getSessionByIdFromCache(session._sessionId));
    EXPECT_TRUE(data.deleteSession(session._sessionId));
    EXPECT_TRUE(data.getSessionByIdFromCache(session._sessionId));
}

// 验证 MySQL 不可连接时，Redis 的回填、查询和删除仍能工作。
TEST_F(SessionDataTest, RedisInterfacesWorkWithoutMysql) {
    SessionData data(biteodb::DBFactory::mysql(badMysqlSettings()), _redis);
    const auto session = makeSession(makeUser()._userId);
    EXPECT_FALSE(data.getSessionByIdFromCache(session._sessionId));
    data.updateSessionCache(session);
    EXPECT_EQ(data.getSessionByIdFromCache(session._sessionId)->_userId, session._userId);
    expectError([&] { data.getSessionById(session._sessionId); }, chat2Data::ErrorCode::USER_MYSQL_ERROR);
    EXPECT_TRUE(data.deleteSessionFromCache(session._sessionId));
    EXPECT_FALSE(data.deleteSessionFromCache(session._sessionId));
}

// 验证指定会话删除不影响同一用户的其他会话。
TEST_F(SessionDataTest, MultipleSessionsBelongToOneUser) {
    SessionData data(_database, _redis);
    const auto user = makeUser();
    const auto first = makeSession(user._userId);
    const auto second = makeSession(user._userId);
    data.saveSession(first);
    data.saveSession(second);
    EXPECT_TRUE(data.deleteSession(first._sessionId));
    EXPECT_FALSE(data.getSessionById(first._sessionId));
    EXPECT_EQ(data.getSessionById(second._sessionId)->_userId, user._userId);
}

// 验证重复 ID 不会覆盖 MySQL 原记录。
TEST_F(SessionDataTest, RejectsDuplicateSessionId) {
    SessionData data(_database, _redis);
    auto session = makeSession(makeUser()._userId);
    data.saveSession(session);
    session._userId = makeUser()._userId;
    expectError([&] { data.saveSession(session); }, chat2Data::ErrorCode::USER_DUPLICATE_DATA);
    EXPECT_NE(data.getSessionById(session._sessionId)->_userId, session._userId);
}

// 验证会话 Hash 固定 259200 秒过期，过期后的缓存查询不回源 MySQL。
TEST_F(SessionDataTest, UsesThreeDayTtlAndCacheMissStaysEmpty) {
    SessionData data(_database, _redis);
    const auto session = makeSession(makeUser()._userId);
    data.saveSession(session);
    data.updateSessionCache(session);
    const auto key = "session:" + session._sessionId;
    EXPECT_EQ(_redis->type(key), "hash");
    EXPECT_EQ(_redis->hlen(key), 2);
    EXPECT_GT(_redis->ttl(key), 259190);
    EXPECT_LE(_redis->ttl(key), 259200);
    _redis->pexpire(key, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_FALSE(data.getSessionByIdFromCache(session._sessionId));
    EXPECT_TRUE(data.getSessionById(session._sessionId));
    EXPECT_FALSE(data.getSessionByIdFromCache(session._sessionId));
}

// 验证数据库中没有记录时，数据库删除也不会处理孤立缓存。
TEST_F(SessionDataTest, MysqlDeleteDoesNotTouchOrphanedCache) {
    SessionData data(_database, _redis);
    const auto session = makeSession(makeUser()._userId);
    data.updateSessionCache(session);
    EXPECT_FALSE(data.getSessionById(session._sessionId));
    EXPECT_FALSE(data.deleteSession(session._sessionId));
    EXPECT_TRUE(data.getSessionByIdFromCache(session._sessionId));
}

// 验证缓存损坏只报告缓存错误，不执行回源或修复。
TEST_F(SessionDataTest, InvalidCacheIsReportedWithoutFallback) {
    SessionData data(_database, _redis);
    const auto session = makeSession(makeUser()._userId);
    data.saveSession(session);
    data.updateSessionCache(session);
    const auto key = "session:" + session._sessionId;
    _redis->hset(key, "userId", "invalid json");
    expectError([&] { data.getSessionByIdFromCache(session._sessionId); },
                chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
    EXPECT_TRUE(data.getSessionById(session._sessionId));
    expectError([&] { data.getSessionByIdFromCache(session._sessionId); },
                chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
    _redis->set(key, "wrong type");
    expectError([&] { data.getSessionByIdFromCache(session._sessionId); }, chat2Data::ErrorCode::USER_REDIS_ERROR);
    EXPECT_TRUE(data.getSessionById(session._sessionId));
    EXPECT_EQ(_redis->type(key), "string");
}

// 验证后端故障只由相应的接口报告。
TEST_F(SessionDataTest, BackendErrorsRemainSeparated) {
    const auto session = makeSession(makeUser()._userId);
    SessionData badRedis(_database, biteredis::RedisFactory::create(badRedisSettings()));
    badRedis.saveSession(session);
    expectError([&] { badRedis.updateSessionCache(session); }, chat2Data::ErrorCode::USER_REDIS_ERROR);
    expectError([&] { badRedis.deleteSessionFromCache(session._sessionId); }, chat2Data::ErrorCode::USER_REDIS_ERROR);
    EXPECT_TRUE(badRedis.deleteSession(session._sessionId));
    SessionData badMysql(biteodb::DBFactory::mysql(badMysqlSettings()), _redis);
    badMysql.updateSessionCache(session);
    expectError([&] { badMysql.saveSession(session); }, chat2Data::ErrorCode::USER_MYSQL_ERROR);
    expectError([&] { badMysql.getSessionById(session._sessionId); }, chat2Data::ErrorCode::USER_MYSQL_ERROR);
    expectError([&] { badMysql.deleteSession(session._sessionId); }, chat2Data::ErrorCode::USER_MYSQL_ERROR);
    EXPECT_TRUE(badMysql.getSessionByIdFromCache(session._sessionId));
}

// 验证各接口拒绝空会话信息和空会话 ID。
TEST_F(SessionDataTest, RejectsInvalidArguments) {
    SessionData data(_database, _redis);
    const auto invalid = chat2Data::ErrorCode::USER_INVALID_ARGUMENT;
    expectError([&] { data.saveSession(SessionInfo{}); }, invalid);
    expectError([&] { data.getSessionById(""); }, invalid);
    expectError([&] { data.deleteSession(""); }, invalid);
    expectError([&] { data.updateSessionCache(SessionInfo{}); }, invalid);
    expectError([&] { data.getSessionByIdFromCache(""); }, invalid);
    expectError([&] { data.deleteSessionFromCache(""); }, invalid);
}

}  // namespace
}  // namespace userService::test
