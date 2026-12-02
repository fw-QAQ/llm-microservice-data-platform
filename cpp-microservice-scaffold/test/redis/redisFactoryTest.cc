#include <chrono>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>
#include <sw/redis++/queued_redis.h>

#include "redis.h"

namespace {

biteredis::redis_settings validSettings() {
    biteredis::redis_settings settings;
    settings.host = "127.0.0.1";
    settings.port = 1;
    return settings;
}

// 验证合法配置创建原生客户端，创建过程不主动连接 Redis。
TEST(RedisFactoryTest, CreatesClientWithoutConnecting) {
    const auto client = biteredis::RedisFactory::create(validSettings());
    ASSERT_NE(client, nullptr);
}

// 验证主机为空时在发起网络操作之前拒绝配置。
TEST(RedisFactoryTest, RejectsEmptyHost) {
    auto settings = validSettings();
    settings.host.clear();
    EXPECT_THROW(biteredis::RedisFactory::create(settings), std::invalid_argument);
}

// 验证 TCP 端口的下界和上界，避免无效端口进入 Redis++。
TEST(RedisFactoryTest, RejectsInvalidPorts) {
    auto settings = validSettings();
    for (const int port : {-1, 0, 65536}) {
        settings.port = port;
        EXPECT_THROW(biteredis::RedisFactory::create(settings), std::invalid_argument);
    }
}

// 验证负数据库索引被拒绝。
TEST(RedisFactoryTest, RejectsNegativeDatabaseIndex) {
    auto settings = validSettings();
    settings.db = -1;
    EXPECT_THROW(biteredis::RedisFactory::create(settings), std::invalid_argument);
}

// 验证容量为 0 的连接池被拒绝。
TEST(RedisFactoryTest, RejectsEmptyConnectionPool) {
    auto settings = validSettings();
    settings.connection_pool_size = 0;
    EXPECT_THROW(biteredis::RedisFactory::create(settings), std::invalid_argument);
}

class RedisFactoryIntegrationTest : public testing::Test {
protected:
    void SetUp() override {
        const char* password = std::getenv("REDIS_PASSWORD");
        if (password == nullptr || password[0] == '\0') {
            GTEST_SKIP() << "Set REDIS_PASSWORD to run Redis integration tests";
        }

        const char* host = std::getenv("REDIS_HOST");
        const char* port = std::getenv("REDIS_PORT");
        const char* user = std::getenv("REDIS_USER");
        _settings.host = host != nullptr ? host : "redis-service";
        _settings.port = port != nullptr ? std::stoi(port) : 6379;
        _settings.user = user != nullptr ? user : "default";
        _settings.passwd = password;
        _settings.connection_pool_size = 1;
        _client = biteredis::RedisFactory::create(_settings);
        ASSERT_EQ(_client->ping(), "PONG");

        const auto timestamp = std::chrono::high_resolution_clock::now().time_since_epoch().count();
        _key = "codex:redisFactoryTest:" + std::to_string(timestamp);
    }

    void TearDown() override {
        if (_client != nullptr && !_key.empty()) {
            try {
                _client->del(_key);
            } catch (const sw::redis::Error& error) {
                ADD_FAILURE() << "Failed to clean Redis test key: " << error.what();
            }
        }
    }

    biteredis::redis_settings _settings;  // 当前测试使用的连接配置，密码从环境变量读取。
    std::shared_ptr<sw::redis::Redis> _client;  // 工厂创建的原生 Redis++ 客户端。
    std::string _key;  // 当前用例独占的 Redis 键，只清理本用例的数据。
};

// 验证工厂返回的客户端支持原生 Hash、过期时间和事务操作。
TEST_F(RedisFactoryIntegrationTest, SupportsHashExpiryAndTransactions) {
    auto transaction = _client->transaction();
    auto replies = transaction.hset(_key, "userId", "test-user").expire(_key, 60).exec();
    EXPECT_EQ(replies.get<long long>(0), 1);
    EXPECT_TRUE(replies.get<bool>(1));
    const auto value = _client->hget(_key, "userId");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, "test-user");
    EXPECT_EQ(_client->type(_key), "hash");
    EXPECT_GT(_client->ttl(_key), 0);
    EXPECT_LE(_client->ttl(_key), 60);
}

// 验证认证密码确实被转交给 Redis++，错误密码在首次命令时抛出异常。
TEST_F(RedisFactoryIntegrationTest, RejectsIncorrectPasswordOnCommand) {
    auto settings = _settings;
    settings.passwd += "-incorrect";
    const auto client = biteredis::RedisFactory::create(settings);
    EXPECT_THROW(client->ping(), sw::redis::Error);
}

// 验证 ACL 用户名被转交给 Redis++，不存在的用户无法通过认证。
TEST_F(RedisFactoryIntegrationTest, RejectsUnknownUserOnCommand) {
    auto settings = _settings;
    settings.user = _key;
    const auto client = biteredis::RedisFactory::create(settings);
    EXPECT_THROW(client->ping(), sw::redis::Error);
}

// 验证数据库索引生效：在 1 号库写入的专属测试键不会出现在默认 0 号库。
TEST_F(RedisFactoryIntegrationTest, SelectsConfiguredDatabase) {
    auto settings = _settings;
    settings.db = 1;
    const auto client = biteredis::RedisFactory::create(settings);
    ASSERT_TRUE(client->set(_key, "db-one", std::chrono::seconds(60)));
    try {
        const auto value = client->get(_key);
        EXPECT_TRUE(value.has_value());
        if (value) {
            EXPECT_EQ(*value, "db-one");
        }
        EXPECT_FALSE(_client->get(_key).has_value());
    } catch (...) {
        client->del(_key);
        throw;
    }
    EXPECT_EQ(client->del(_key), 1);
}

}  // namespace
