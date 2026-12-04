#include <chrono>
#include <memory>
#include <sstream>
#include <thread>

#include <bite_scaffold/json_util.h>
#include <bite_scaffold/log.h>
#include <spdlog/sinks/ostream_sink.h>

#include "testSupport.h"
#include "sessionData.h"
#include "userData.h"
#include "userEntity.h"
#include "verifyCodeData.h"

namespace userService::test {
namespace {

using UserDataTest = DataTest;

// 数据类只保存外部注入的对象，空依赖属于组装错误。
TEST_F(UserDataTest, RejectsNullInjectedDependencies) {
    expectError([&] { UserData data(nullptr, _redis); }, chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    expectError([&] { UserData data(_database, nullptr); }, chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    expectError([&] { UserData data(nullptr, nullptr); }, chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
}

TEST_F(UserDataTest, SharesInjectedConnectionsAcrossAllDataClassesAndRetainsTheirLifetime) {
    auto database = biteodb::DBFactory::mysql(_mysqlSettings);
    auto redis = biteredis::RedisFactory::create(_redisSettings);
    std::weak_ptr<odb::database> databaseLifetime = database;
    std::weak_ptr<sw::redis::Redis> redisLifetime = redis;
    auto users = std::make_unique<UserData>(database, redis);
    auto sessions = std::make_unique<SessionData>(database, redis);
    auto codes = std::make_unique<VerifyCodeData>(redis);

    // 创建方释放本地引用后，数据层仍持有同一组对象并能完成真实读写。
    database.reset();
    redis.reset();
    ASSERT_FALSE(databaseLifetime.expired());
    ASSERT_FALSE(redisLifetime.expired());
    const auto user = makeUser();
    const auto session = makeSession(user._userId);
    const auto code = makeCode();
    users->saveUser(user);
    sessions->saveSession(session);
    codes->saveVerifyCode(code);
    EXPECT_TRUE(users->getUserById(user._userId));
    EXPECT_TRUE(sessions->getSessionById(session._sessionId));
    EXPECT_TRUE(codes->getVerifyCodeById(code._codeId));

    // 用户和会话各持有 MySQL，三个数据对象共同持有 Redis，最后一个使用方释放后才销毁。
    users.reset();
    EXPECT_FALSE(databaseLifetime.expired());
    EXPECT_FALSE(redisLifetime.expired());
    sessions.reset();
    EXPECT_TRUE(databaseLifetime.expired());
    EXPECT_FALSE(redisLifetime.expired());
    codes.reset();
    EXPECT_TRUE(redisLifetime.expired());
}

// 验证 Redis 不可连接时，全部 MySQL 接口仍能正常工作且不产生缓存。
TEST_F(UserDataTest, MysqlInterfacesWorkWithoutRedis) {
    UserData data(_database, biteredis::RedisFactory::create(badRedisSettings()));
    auto user = makeUser();
    user._password = "encrypted-\\-\"-result";
    user._status = UserStatus::ONLINE;
    data.saveUser(user);
    for (const auto& result : {data.getUserById(user._userId), data.getUserByNickname(user._nickname),
                               data.getUserByEmail(user._email)}) {
        ASSERT_TRUE(result);
        EXPECT_EQ(result->_userId, user._userId);
        EXPECT_EQ(result->_nickname, user._nickname);
        EXPECT_EQ(result->_email, user._email);
        EXPECT_EQ(result->_password, user._password);
        EXPECT_EQ(result->_status, UserStatus::ONLINE);
    }
    EXPECT_TRUE(data.isNicknameExists(user._nickname));
    EXPECT_TRUE(data.isEmailExists(user._email));
    for (const auto& key : _keys) {
        EXPECT_EQ(_redis->exists(key), 0);
    }
}

// 验证同一业务 ID 保存为更新，保留数据库主键，并替换全部可更新业务字段。
TEST_F(UserDataTest, SavesExistingUserWithoutChangingDatabaseId) {
    UserData data(_database, biteredis::RedisFactory::create(badRedisSettings()));
    const auto original = makeUser();
    data.saveUser(original);
    const auto saved = loadUser(original._userId);
    ASSERT_NE(saved, nullptr);
    const auto databaseId = saved->getId();
    auto updated = makeUser();
    updated._userId = original._userId;
    updated._password = "updated-encrypted-password";
    updated._status = UserStatus::ONLINE;
    EXPECT_NO_THROW(data.saveUser(updated));
    EXPECT_NO_THROW(data.saveUser(updated));
    const auto stored = loadUser(original._userId);
    ASSERT_NE(stored, nullptr);
    EXPECT_EQ(stored->getId(), databaseId);
    EXPECT_EQ(stored->getNickname(), updated._nickname);
    EXPECT_EQ(stored->getEmail(), updated._email);
    EXPECT_EQ(stored->getPassword(), updated._password);
    EXPECT_EQ(stored->getStatus(), UserStatus::ONLINE);
    EXPECT_FALSE(data.getUserByNickname(original._nickname));
    EXPECT_FALSE(data.getUserByEmail(original._email));
    const auto byNickname = data.getUserByNickname(updated._nickname);
    const auto byEmail = data.getUserByEmail(updated._email);
    ASSERT_TRUE(byNickname);
    ASSERT_TRUE(byEmail);
    EXPECT_EQ(byNickname->_userId, original._userId);
    EXPECT_EQ(byEmail->_userId, original._userId);
}

// 验证会话状态同步只更新状态，不会用调用方的旧资料覆盖数据库中更新后的用户字段。
TEST_F(UserDataTest, StatusSynchronizationPreservesCurrentProfile) {
    UserData data(_database, biteredis::RedisFactory::create(badRedisSettings()));
    const auto original = makeUser();
    data.saveUser(original);
    auto updated = makeUser();
    updated._userId = original._userId;
    updated._password = "newer-encrypted-password";
    updated._status = UserStatus::ONLINE;
    data.saveUser(updated);
    data.saveUser(original, true);
    const auto stored = data.getUserById(original._userId);
    ASSERT_TRUE(stored);
    EXPECT_EQ(stored->_nickname, updated._nickname);
    EXPECT_EQ(stored->_email, updated._email);
    EXPECT_EQ(stored->_password, updated._password);
    EXPECT_EQ(stored->_status, UserStatus::OFFLINE);
}

// 验证用户默认离线，ONLINE 和 OFFLINE 均可在 MySQL 与三个缓存索引间正确往返。
TEST_F(UserDataTest, OnlineAndOfflineStatusesRoundTrip) {
    UserData data(_database, _redis);
    EXPECT_EQ(UserInfo{}._status, UserStatus::OFFLINE);
    EXPECT_EQ(chat2Data::UserEntity{}.getStatus(), UserStatus::OFFLINE);
    for (const auto status : {UserStatus::OFFLINE, UserStatus::ONLINE}) {
        auto user = makeUser();
        user._status = status;
        data.saveUser(user);
        data.updateUserCache(user);
        for (const auto& result : {data.getUserById(user._userId), data.getUserByNickname(user._nickname),
                                   data.getUserByEmail(user._email), data.getUserByIdFromCache(user._userId),
                                   data.getUserByNicknameFromCache(user._nickname),
                                   data.getUserByEmailFromCache(user._email)}) {
            ASSERT_TRUE(result);
            EXPECT_EQ(result->_status, status);
        }
        const auto value = _redis->hget("user:" + user._userId, "status");
        ASSERT_TRUE(value);
        Json::Value storedStatus;
        std::string error;
        ASSERT_TRUE(bitejson::unserialize(*value, &storedStatus, &error));
        EXPECT_EQ(storedStatus.asInt(), static_cast<int>(status));
    }
}

// 验证 MySQL 查询不会读缓存，也不会修复或覆盖旧缓存。
TEST_F(UserDataTest, MysqlReadsIgnoreCacheContents) {
    UserData data(_database, _redis);
    const auto user = makeUser();
    data.saveUser(user);
    auto cached = user;
    cached._password = "old-cached-password";
    cached._status = UserStatus::ONLINE;
    data.updateUserCache(cached);
    EXPECT_EQ(data.getUserById(user._userId)->_password, user._password);
    EXPECT_EQ(data.getUserByNickname(user._nickname)->_password, user._password);
    EXPECT_EQ(data.getUserByEmail(user._email)->_status, UserStatus::OFFLINE);
    EXPECT_EQ(data.getUserByIdFromCache(user._userId)->_password, cached._password);
}

// 验证保存 MySQL 记录不会自动删除三个缓存键。
TEST_F(UserDataTest, SaveDoesNotInvalidateRedis) {
    UserData data(_database, _redis);
    auto user = makeUser();
    auto cached = user;
    cached._password = "old-cached-password";
    data.updateUserCache(cached);
    data.saveUser(user);
    ASSERT_NE(loadUser(user._userId), nullptr);
    for (const auto& key : _keys) {
        EXPECT_EQ(_redis->exists(key), 1);
    }
    user._password = "updated-encrypted-password";
    data.saveUser(user);
    EXPECT_EQ(loadUser(user._userId)->getPassword(), user._password);
    EXPECT_EQ(data.getUserByIdFromCache(user._userId)->_password, cached._password);
}

// 验证仅有缓存数据时，MySQL 查询和存在性检查仍返回不存在。
TEST_F(UserDataTest, CacheCannotPretendToBeMysqlRecord) {
    UserData data(_database, _redis);
    const auto user = makeUser();
    data.updateUserCache(user);
    EXPECT_FALSE(data.getUserById(user._userId));
    EXPECT_FALSE(data.getUserByNickname(user._nickname));
    EXPECT_FALSE(data.getUserByEmail(user._email));
    EXPECT_FALSE(data.isNicknameExists(user._nickname));
    EXPECT_FALSE(data.isEmailExists(user._email));
    EXPECT_TRUE(data.getUserByIdFromCache(user._userId));
}

// 验证 MySQL 不可连接时，三个 Redis 查询入口仍可独立读写。
TEST_F(UserDataTest, RedisInterfacesWorkWithoutMysql) {
    UserData data(biteodb::DBFactory::mysql(badMysqlSettings()), _redis);
    auto user = makeUser();
    user._nickname = u8"测试" + user._nickname;
    _keys.push_back("user:nickname:" + user._nickname);
    EXPECT_FALSE(data.getUserByIdFromCache(user._userId));
    EXPECT_FALSE(data.getUserByNicknameFromCache(user._nickname));
    EXPECT_FALSE(data.getUserByEmailFromCache(user._email));
    data.updateUserCache(user);
    EXPECT_EQ(data.getUserByIdFromCache(user._userId)->_nickname, user._nickname);
    EXPECT_EQ(data.getUserByNicknameFromCache(user._nickname)->_email, user._email);
    EXPECT_EQ(data.getUserByEmailFromCache(user._email)->_password, user._password);
    expectError([&] { data.getUserById(user._userId); }, chat2Data::ErrorCode::USER_MYSQL_ERROR);
}

// 验证用户缓存为规定的 Hash 和 JSON 字段，固定 3600 秒过期。
TEST_F(UserDataTest, WritesHashFieldsWithOneHourTtl) {
    UserData data(_database, _redis);
    const auto user = makeUser();
    data.updateUserCache(user);
    for (const auto& key : _keys) {
        EXPECT_EQ(_redis->type(key), "hash");
        EXPECT_EQ(_redis->hlen(key), 5);
        EXPECT_GT(_redis->ttl(key), 3590);
        EXPECT_LE(_redis->ttl(key), 3600);
        const auto value = _redis->hget(key, "userId");
        ASSERT_TRUE(value);
        Json::Value decoded;
        std::string error;
        ASSERT_TRUE(bitejson::unserialize(*value, &decoded, &error));
        EXPECT_EQ(decoded.asString(), user._userId);
    }
}

// 验证唯一约束仍由 MySQL 执行，失败写入不会改变已有记录。
TEST_F(UserDataTest, UniqueConstraintsRollbackFailedWrites) {
    UserData data(_database, _redis);
    const auto original = makeUser();
    data.saveUser(original);
    auto byNickname = makeUser();
    byNickname._nickname = original._nickname;
    expectError([&] { data.saveUser(byNickname); }, chat2Data::ErrorCode::USER_DUPLICATE_DATA);
    EXPECT_EQ(loadUser(byNickname._userId), nullptr);
    auto byEmail = makeUser();
    byEmail._email = original._email;
    expectError([&] { data.saveUser(byEmail); }, chat2Data::ErrorCode::USER_DUPLICATE_DATA);
    EXPECT_EQ(loadUser(byEmail._userId), nullptr);
    const auto other = makeUser();
    data.saveUser(other);
    auto updated = original;
    updated._nickname = other._nickname;
    expectError([&] { data.saveUser(updated); }, chat2Data::ErrorCode::USER_DUPLICATE_DATA);
    updated = original;
    updated._email = other._email;
    expectError([&] { data.saveUser(updated); }, chat2Data::ErrorCode::USER_DUPLICATE_DATA);
    EXPECT_EQ(loadUser(original._userId)->getNickname(), original._nickname);
    EXPECT_EQ(loadUser(original._userId)->getEmail(), original._email);
    EXPECT_EQ(loadUser(other._userId)->getNickname(), other._nickname);
}

// 验证缓存损坏直接报错，不隐式查询 MySQL 或修复缓存。
TEST_F(UserDataTest, InvalidCacheIsReportedWithoutFallback) {
    UserData data(_database, _redis);
    const auto user = makeUser();
    data.saveUser(user);
    data.updateUserCache(user);
    _redis->hset("user:" + user._userId, "status", "\"bad-type\"");
    expectError([&] { data.getUserByIdFromCache(user._userId); }, chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
    EXPECT_TRUE(data.getUserById(user._userId));
    expectError([&] { data.getUserByIdFromCache(user._userId); }, chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
    _redis->hset("user:" + user._userId, "status", "2");
    expectError([&] { data.getUserByIdFromCache(user._userId); }, chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
    _redis->set("user:" + user._userId, "wrong type");
    expectError([&] { data.getUserByIdFromCache(user._userId); }, chat2Data::ErrorCode::USER_REDIS_ERROR);
    EXPECT_TRUE(data.getUserById(user._userId));
    EXPECT_EQ(_redis->type("user:" + user._userId), "string");
}

// 验证两个后端的故障仅由对应接口报告。
TEST_F(UserDataTest, BackendErrorsRemainSeparated) {
    const auto user = makeUser();
    UserData badRedis(_database, biteredis::RedisFactory::create(badRedisSettings()));
    badRedis.saveUser(user);
    EXPECT_TRUE(badRedis.getUserById(user._userId));
    expectError([&] { badRedis.getUserByIdFromCache(user._userId); }, chat2Data::ErrorCode::USER_REDIS_ERROR);
    expectError([&] { badRedis.updateUserCache(user); }, chat2Data::ErrorCode::USER_REDIS_ERROR);
    UserData badMysql(biteodb::DBFactory::mysql(badMysqlSettings()), _redis);
    badMysql.updateUserCache(user);
    expectError([&] { badMysql.saveUser(user); }, chat2Data::ErrorCode::USER_MYSQL_ERROR);
    expectError([&] { badMysql.isNicknameExists(user._nickname); }, chat2Data::ErrorCode::USER_MYSQL_ERROR);
    EXPECT_TRUE(badMysql.getUserByNicknameFromCache(user._nickname));
}

// 验证缓存到期后仍保持未命中，MySQL 查询不会自动回填。
TEST_F(UserDataTest, ExpiredCacheStaysMissingAfterMysqlRead) {
    UserData data(_database, _redis);
    const auto user = makeUser();
    data.saveUser(user);
    data.updateUserCache(user);
    _redis->pexpire("user:" + user._userId, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_FALSE(data.getUserByIdFromCache(user._userId));
    EXPECT_TRUE(data.getUserById(user._userId));
    EXPECT_FALSE(data.getUserByIdFromCache(user._userId));
}

// 验证各数据接口拒绝空用户信息和空查询值。
TEST_F(UserDataTest, RejectsInvalidArguments) {
    UserData data(_database, _redis);
    const auto invalid = chat2Data::ErrorCode::USER_INVALID_ARGUMENT;
    expectError([&] { data.saveUser(UserInfo{}); }, invalid);
    expectError([&] { data.updateUserCache(UserInfo{}); }, invalid);
    auto invalidStatus = makeUser();
    invalidStatus._status = static_cast<UserStatus>(2);
    expectError([&] { data.saveUser(invalidStatus); }, invalid);
    expectError([&] { data.updateUserCache(invalidStatus); }, invalid);
    expectError([&] { data.getUserById(""); }, invalid);
    expectError([&] { data.getUserByNickname(""); }, invalid);
    expectError([&] { data.getUserByEmail(""); }, invalid);
    expectError([&] { data.getUserByIdFromCache(""); }, invalid);
    expectError([&] { data.getUserByNicknameFromCache(""); }, invalid);
    expectError([&] { data.getUserByEmailFromCache(""); }, invalid);
    expectError([&] { data.isNicknameExists(""); }, invalid);
    expectError([&] { data.isEmailExists(""); }, invalid);
}

// 验证查询文本仍通过 ODB 绑定，带引号的输入不会扩大查询范围。
TEST_F(UserDataTest, QueryValuesAreBoundParameters) {
    UserData data(_database, _redis);
    data.saveUser(makeUser());
    EXPECT_FALSE(data.getUserByNickname("' OR 1=1 --"));
    EXPECT_FALSE(data.getUserByEmail("' OR 1=1 --"));
}

// 验证异常位置直接使用脚手架 ERR 产生可读日志。
TEST_F(UserDataTest, ErrorsUseScaffoldLogger) {
    std::ostringstream output;
    const auto logger = bitelog::g_logger;
    const auto sinks = logger->sinks();
    const auto level = logger->level();
    logger->sinks().push_back(std::make_shared<spdlog::sinks::ostream_sink_mt>(output));
    logger->set_level(spdlog::level::err);
    try {
        UserData data(_database, _redis);
        expectError([&] { data.saveUser(UserInfo{}); }, chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        logger->flush();
    } catch (...) {
        logger->sinks() = sinks;
        logger->set_level(level);
        throw;
    }
    logger->sinks() = sinks;
    logger->set_level(level);
    EXPECT_NE(output.str().find(u8"用户必填字段不能为空"), std::string::npos);
}

}  // namespace
}  // namespace userService::test
