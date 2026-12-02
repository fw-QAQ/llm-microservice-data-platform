#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

#include <bite_scaffold/json_util.h>
#include <sw/redis++/redis.h>

#include "testSupport.h"
#include "verifyCodeData.h"

namespace userService::test {
namespace {

using VerifyCodeDataTest = DataTest;
using chat2Data::ErrorCode;

// 验证空客户端和空验证码 ID 被拒绝。
TEST_F(VerifyCodeDataTest, RejectsInvalidConfigurationAndEmptyId) {
    auto invalid = _redisSettings;
    invalid.host.clear();
    expectError([&] { VerifyCodeData data(invalid); }, ErrorCode::USER_INVALID_ARGUMENT);
    VerifyCodeData data(_redisSettings);
    expectError([&] { data.getVerifyCodeById(""); }, ErrorCode::USER_INVALID_ARGUMENT);
    expectError([&] { data.deleteVerifyCode(""); }, ErrorCode::USER_INVALID_ARGUMENT);
}

// 验证不完整或已经使用的记录不能作为新验证码保存。
TEST_F(VerifyCodeDataTest, RejectsInvalidRecords) {
    VerifyCodeData data(_redisSettings);
    expectError([&] { data.saveVerifyCode(VerifyCodeInfo{}); }, ErrorCode::USER_INVALID_ARGUMENT);
    auto code = makeCode();
    code._code.clear();
    expectError([&] { data.saveVerifyCode(code); }, ErrorCode::USER_INVALID_ARGUMENT);
    code = makeCode();
    code._email.clear();
    expectError([&] { data.saveVerifyCode(code); }, ErrorCode::USER_INVALID_ARGUMENT);
    code = makeCode();
    code._createdAt = 0;
    expectError([&] { data.saveVerifyCode(code); }, ErrorCode::USER_INVALID_ARGUMENT);
    code = makeCode();
    code._used = true;
    expectError([&] { data.saveVerifyCode(code); }, ErrorCode::USER_INVALID_ARGUMENT);
}

// 验证所有字段通过 JSON 正确保存和还原，读取本身不会消费验证码。
TEST_F(VerifyCodeDataTest, SavesAndReadsAllFields) {
    VerifyCodeData data(_redisSettings);
    auto code = makeCode();
    code._code = "code-\"-\\";
    data.saveVerifyCode(code);
    for (int count = 0; count < 2; ++count) {
        const auto result = data.getVerifyCodeById(code._codeId);
        ASSERT_TRUE(result);
        EXPECT_EQ(result->_codeId, code._codeId);
        EXPECT_EQ(result->_code, code._code);
        EXPECT_EQ(result->_email, code._email);
        EXPECT_EQ(result->_createdAt, code._createdAt);
        EXPECT_FALSE(result->_used);
    }
}

// 验证缓存为完整 JSON 字符串，包含使用状态且固定 300 秒过期。
TEST_F(VerifyCodeDataTest, UsesJsonWithFiveMinuteTtl) {
    VerifyCodeData data(_redisSettings);
    const auto code = makeCode();
    data.saveVerifyCode(code);
    const auto key = "verifyCode:" + code._codeId;
    EXPECT_EQ(_redis->type(key), "string");
    const auto value = _redis->get(key);
    ASSERT_TRUE(value);
    Json::Value codeJson;
    std::string error;
    ASSERT_TRUE(bitejson::unserialize(*value, &codeJson, &error));
    EXPECT_EQ(codeJson.size(), 5);
    EXPECT_EQ(codeJson["codeId"].asString(), code._codeId);
    EXPECT_GT(_redis->ttl(key), 290);
    EXPECT_LE(_redis->ttl(key), 300);
    EXPECT_EQ(codeJson["used"].asInt(), 0);
}

// 验证不存在的记录返回空，删除不会创建新键。
TEST_F(VerifyCodeDataTest, MissingRecordIsNotCreatedByDeletion) {
    VerifyCodeData data(_redisSettings);
    const auto code = makeCode();
    EXPECT_FALSE(data.getVerifyCodeById(code._codeId));
    EXPECT_FALSE(data.deleteVerifyCode(code._codeId));
    EXPECT_EQ(_redis->exists("verifyCode:" + code._codeId), 0);
}

// 验证删除是标记已使用，不能重复消费，物理记录及原始 TTL 保留。
TEST_F(VerifyCodeDataTest, MarksUsedWithoutDeletingOrExtendingTtl) {
    VerifyCodeData data(_redisSettings);
    const auto code = makeCode();
    data.saveVerifyCode(code);
    const auto key = "verifyCode:" + code._codeId;
    ASSERT_TRUE(_redis->pexpire(key, 5000));
    EXPECT_TRUE(data.deleteVerifyCode(code._codeId));
    EXPECT_FALSE(data.deleteVerifyCode(code._codeId));
    EXPECT_FALSE(data.getVerifyCodeById(code._codeId));
    EXPECT_EQ(_redis->exists(key), 1);
    const auto value = _redis->get(key);
    ASSERT_TRUE(value);
    Json::Value codeJson;
    std::string error;
    ASSERT_TRUE(bitejson::unserialize(*value, &codeJson, &error));
    EXPECT_EQ(codeJson["used"].asInt(), 1);
    EXPECT_EQ(codeJson["code"].asString(), code._code);
    EXPECT_GT(_redis->pttl(key), 0);
    EXPECT_LE(_redis->pttl(key), 5000);
}

// 验证普通读取不会续期。
TEST_F(VerifyCodeDataTest, ReadingDoesNotExtendTtl) {
    VerifyCodeData data(_redisSettings);
    const auto code = makeCode();
    data.saveVerifyCode(code);
    const auto key = "verifyCode:" + code._codeId;
    _redis->pexpire(key, 5000);
    EXPECT_TRUE(data.getVerifyCodeById(code._codeId));
    EXPECT_LE(_redis->pttl(key), 5000);
}

// 验证同一 ID 在 TTL 内不能被覆盖，使用后也不能通过保存操作复活。
TEST_F(VerifyCodeDataTest, RejectsOverwritingExistingId) {
    VerifyCodeData data(_redisSettings);
    auto code = makeCode();
    data.saveVerifyCode(code);
    code._code = "different";
    expectError([&] { data.saveVerifyCode(code); }, ErrorCode::USER_VERIFY_CODE_EXISTS);
    EXPECT_NE(data.getVerifyCodeById(code._codeId)->_code, code._code);
    ASSERT_TRUE(data.deleteVerifyCode(code._codeId));
    expectError([&] { data.saveVerifyCode(code); }, ErrorCode::USER_VERIFY_CODE_EXISTS);
    EXPECT_FALSE(data.getVerifyCodeById(code._codeId));
}

// 验证 TTL 物理过期后查询和删除均无结果，删除不会重建缓存。
TEST_F(VerifyCodeDataTest, ExpiredRecordCannotBeConsumed) {
    VerifyCodeData data(_redisSettings);
    const auto code = makeCode();
    data.saveVerifyCode(code);
    const auto key = "verifyCode:" + code._codeId;
    _redis->pexpire(key, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_FALSE(data.getVerifyCodeById(code._codeId));
    EXPECT_FALSE(data.deleteVerifyCode(code._codeId));
    EXPECT_EQ(_redis->exists(key), 0);
}

// 验证损坏 JSON、缺失字段和非法使用状态不会作为有效验证码返回。
TEST_F(VerifyCodeDataTest, RejectsMalformedCacheFields) {
    VerifyCodeData data(_redisSettings);
    for (int type = 0; type < 6; ++type) {
        const auto code = makeCode();
        data.saveVerifyCode(code);
        const auto key = "verifyCode:" + code._codeId;
        Json::Value codeJson;
        std::string error;
        ASSERT_TRUE(bitejson::unserialize(*_redis->get(key), &codeJson, &error));
        std::string corrupted;
        if (type == 0) {
            corrupted = "invalid json";
        } else {
            if (type == 1) {
                codeJson.removeMember("createdAt");
            } else if (type == 2) {
                codeJson["used"] = 2;
            } else if (type == 3) {
                codeJson = Json::Value(Json::arrayValue);
            } else if (type == 4) {
                codeJson["codeId"] = "different-code-id";
            } else {
                codeJson["createdAt"] = "invalid timestamp";
            }
            ASSERT_TRUE(bitejson::serialize(codeJson, &corrupted));
        }
        _redis->setex(key, 300, corrupted);
        expectError([&] { data.getVerifyCodeById(code._codeId); }, ErrorCode::USER_CACHE_FORMAT_ERROR);
        expectError([&] { data.deleteVerifyCode(code._codeId); }, ErrorCode::USER_CACHE_FORMAT_ERROR);
        EXPECT_EQ(_redis->get(key).value(), corrupted);
    }
}

// 验证错误的 Redis 数据类型以 Redis 操作异常报告。
TEST_F(VerifyCodeDataTest, RejectsWrongRedisType) {
    VerifyCodeData data(_redisSettings);
    const auto code = makeCode();
    _redis->hset("verifyCode:" + code._codeId, "wrong", "type");
    expectError([&] { data.getVerifyCodeById(code._codeId); }, ErrorCode::USER_REDIS_ERROR);
    expectError([&] { data.deleteVerifyCode(code._codeId); }, ErrorCode::USER_REDIS_ERROR);
}

// 验证 Redis 不可连接时三个接口都报告异常。
TEST_F(VerifyCodeDataTest, RedisFailureIsReportedByAllInterfaces) {
    VerifyCodeData data(badRedisSettings());
    const auto code = makeCode();
    expectError([&] { data.saveVerifyCode(code); }, ErrorCode::USER_REDIS_ERROR);
    expectError([&] { data.getVerifyCodeById(code._codeId); }, ErrorCode::USER_REDIS_ERROR);
    expectError([&] { data.deleteVerifyCode(code._codeId); }, ErrorCode::USER_REDIS_ERROR);
}

// 验证多个数据访问实例并发消费同一条验证码，只有一个调用成功。
TEST_F(VerifyCodeDataTest, ConcurrentConsumptionSucceedsOnlyOnce) {
    VerifyCodeData data(_redisSettings);
    VerifyCodeData other(_redisSettings);
    const auto code = makeCode();
    data.saveVerifyCode(code);
    std::atomic<int> successes{0};
    std::atomic<int> errors{0};
    std::vector<std::thread> threads;
    for (int index = 0; index < 8; ++index) {
        threads.emplace_back([&, index] {
            auto& current = index % 2 == 0 ? data : other;
            try {
                if (current.deleteVerifyCode(code._codeId)) {
                    ++successes;
                }
            } catch (...) {
                ++errors;
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    EXPECT_EQ(successes.load(), 1);
    EXPECT_EQ(errors.load(), 0);
}

// 验证多个数据访问实例并发保存同一 ID 时，只有一个成功且不会互相覆盖。
TEST_F(VerifyCodeDataTest, ConcurrentSavesDoNotOverwriteEachOther) {
    VerifyCodeData data(_redisSettings);
    VerifyCodeData other(_redisSettings);
    const auto code = makeCode();
    std::atomic<int> successes{0};
    std::atomic<int> duplicates{0};
    std::atomic<int> errors{0};
    std::vector<std::thread> threads;
    for (int index = 0; index < 8; ++index) {
        threads.emplace_back([&, index] {
            auto& current = index % 2 == 0 ? data : other;
            try {
                current.saveVerifyCode(code);
                ++successes;
            } catch (const chat2Data::Chat2DataException& error) {
                if (error.getErrorCode() == ErrorCode::USER_VERIFY_CODE_EXISTS) {
                    ++duplicates;
                } else {
                    ++errors;
                }
            } catch (...) {
                ++errors;
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    EXPECT_EQ(successes.load(), 1);
    EXPECT_EQ(duplicates.load(), 7);
    EXPECT_EQ(errors.load(), 0);
}


// 验证重复保存验证码被拒绝，原记录的剩余 TTL 不会重新变为 300 秒。
TEST_F(VerifyCodeDataTest, DuplicateSaveDoesNotExtendTtl) {
    VerifyCodeData data(_redisSettings);
    const auto code = makeCode();
    data.saveVerifyCode(code);
    const auto key = "verifyCode:" + code._codeId;
    ASSERT_TRUE(_redis->pexpire(key, 5000));
    expectError([&] { data.saveVerifyCode(code); }, ErrorCode::USER_VERIFY_CODE_EXISTS);
    EXPECT_GT(_redis->pttl(key), 0);
    EXPECT_LE(_redis->pttl(key), 5000);
}

}  // namespace
}  // namespace userService::test
