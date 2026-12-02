#include <chrono>
#include <cstdlib>
#include <mutex>
#include <stdexcept>

#include <bite_scaffold/log.h>
#include <bite_scaffold/odb.h>
#include <bite_scaffold/redis.h>
#include <odb/database.hxx>
#include <odb/transaction.hxx>

#include "sessionEntity-odb.hxx"
#include "testSupport.h"
#include "userEntity-odb.hxx"
#include "utils.h"

namespace userService::test {
namespace {

/** @brief 读取测试配置。 @param name 环境变量名。 @param fallback 默认值。 @return 配置文本。 */
std::string environment(const char* name, const char* fallback = nullptr) {
    const char* value = std::getenv(name);
    if (value != nullptr) {
        return value;
    }
    if (fallback != nullptr) {
        return fallback;
    }
    throw std::runtime_error(std::string("Missing test environment variable: ") + name);
}

/** @brief 读取测试 MySQL 配置。 @return 不含硬编码密码的连接配置。 */
biteodb::mysql_settings mysqlSettings() {
    biteodb::mysql_settings settings;
    settings.host = environment("CHAT2DATA_MYSQL_HOST", "192.168.88.128");
    settings.port = static_cast<unsigned int>(std::stoul(environment("CHAT2DATA_MYSQL_PORT", "3306")));
    settings.user = environment("CHAT2DATA_MYSQL_USER", "root");
    settings.passwd = environment("CHAT2DATA_MYSQL_PASSWORD");
    settings.db = environment("CHAT2DATA_MYSQL_DATABASE", "chat2Data");
    settings.cset = "utf8mb4";
    return settings;
}

/** @brief 读取测试 Redis 配置。 @return 不含硬编码密码的连接配置。 */
biteredis::redis_settings redisSettings() {
    biteredis::redis_settings settings;
    settings.host = environment("CHAT2DATA_REDIS_HOST", "192.168.88.128");
    settings.port = std::stoi(environment("CHAT2DATA_REDIS_PORT", "6379"));
    settings.passwd = environment("CHAT2DATA_REDIS_PASSWORD");
    settings.db = std::stoi(environment("CHAT2DATA_REDIS_DB", "0"));
    return settings;
}

}  // namespace

void expectError(const std::function<void()>& action, chat2Data::ErrorCode code) {
    try {
        action();
        ADD_FAILURE() << "Expected Chat2DataException";
    } catch (const chat2Data::Chat2DataException& error) {
        EXPECT_EQ(error.getErrorCode(), code);
    }
}

void DataTest::SetUp() {
    static std::once_flag logging;
    std::call_once(logging, [] {
        bitelog::log_settings settings;
        settings.level = 5;
        bitelog::bitelog_init(settings);
    });
    _mysqlSettings = mysqlSettings();
    _redisSettings = redisSettings();
    _database = biteodb::DBFactory::mysql(_mysqlSettings);
    _redis = biteredis::RedisFactory::create(_redisSettings);
    ASSERT_EQ(_redis->ping(), "PONG");
    // SQL: START TRANSACTION;
    odb::transaction transaction(_database->begin());
    // SQL: COMMIT;
    transaction.commit();
}

void DataTest::TearDown() {
    if (_database) {
        try {
            // SQL: START TRANSACTION;
            odb::transaction transaction(_database->begin());
            for (const auto& id : _sessionIds) {
                // SQL: DELETE FROM tbl_session WHERE sessionId = ?;
                _database->erase_query<chat2Data::SessionEntity>(
                    odb::query<chat2Data::SessionEntity>::sessionId == id);
            }
            for (const auto& id : _userIds) {
                // SQL: DELETE FROM tbl_user WHERE userId = ?;
                _database->erase_query<chat2Data::UserEntity>(
                    odb::query<chat2Data::UserEntity>::userId == id);
            }
            // SQL: COMMIT;
            transaction.commit();
        } catch (const odb::exception&) {
            ADD_FAILURE() << "Could not clean this test's MySQL records";
        }
    }
    if (_redis && !_keys.empty()) {
        try {
            _redis->del(_keys.begin(), _keys.end());
        } catch (const sw::redis::Error&) {
            ADD_FAILURE() << "Could not clean this test's Redis keys";
        }
    }
}

UserInfo DataTest::makeUser() {
    const std::string id = "t" + chat2Data::Utils::uuid();
    UserInfo user{id, "n" + id, id + "@test.invalid", "encrypted-test-result", UserStatus::OFFLINE};
    _userIds.push_back(id);
    _keys.insert(_keys.end(), {"user:" + id, "user:nickname:" + user._nickname, "user:email:" + user._email});
    return user;
}

SessionInfo DataTest::makeSession(const std::string& userId) {
    SessionInfo session{"s" + chat2Data::Utils::uuid(), userId};
    _sessionIds.push_back(session._sessionId);
    _keys.push_back("session:" + session._sessionId);
    return session;
}

VerifyCodeInfo DataTest::makeCode() {
    const std::string id = "c" + chat2Data::Utils::uuid();
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    _keys.push_back("verifyCode:" + id);
    return VerifyCodeInfo{id, "654321", id + "@test.invalid", now, false};
}

std::shared_ptr<chat2Data::UserEntity> DataTest::loadUser(const std::string& userId) {
    // SQL: START TRANSACTION;
    odb::transaction transaction(_database->begin());
    // SQL: SELECT id, userId, nickname, email, password, status FROM tbl_user WHERE userId = ?;
    auto user = _database->query_one<chat2Data::UserEntity>(odb::query<chat2Data::UserEntity>::userId == userId);
    // SQL: COMMIT;
    transaction.commit();
    return user;
}

biteodb::mysql_settings DataTest::badMysqlSettings() {
    auto settings = _mysqlSettings;
    settings.host = "127.0.0.1";
    settings.port = 1;
    return settings;
}

biteredis::redis_settings DataTest::badRedisSettings() {
    auto settings = _redisSettings;
    settings.host = "127.0.0.1";
    settings.port = 1;
    return settings;
}

}  // namespace userService::test
