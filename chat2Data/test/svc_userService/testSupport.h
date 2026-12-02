#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <bite_scaffold/odb.h>
#include <bite_scaffold/redis.h>
#include <gtest/gtest.h>

#include "common.h"
#include "errorHandler.h"

namespace odb { class database; }
namespace sw::redis { class Redis; }
namespace chat2Data { class UserEntity; }

namespace userService::test {

/** @brief 验证操作抛出指定项目异常。 @param action 待测操作。 @param code 预期错误码。 */
void expectError(const std::function<void()>& action, chat2Data::ErrorCode code);

class DataTest : public testing::Test {
protected:
    /** @brief 创建文档指定服务的连接并初始化测试日志。 */
    void SetUp() override;
    /** @brief 只清理本用例生成的唯一 ID 对应的数据。 */
    void TearDown() override;
    /** @brief 生成独占的用户测试记录并登记清理项。 @return 用户信息。 */
    UserInfo makeUser();
    /** @brief 生成独占的会话测试记录并登记清理项。 @param userId 用户 ID。 @return 会话信息。 */
    SessionInfo makeSession(const std::string& userId);
    /** @brief 生成独占的验证码测试记录并登记清理项。 @return 验证码信息。 */
    VerifyCodeInfo makeCode();
    /** @brief 绕过缓存查询测试用户。 @param userId 用户 ID。 @return 实体或空指针。 */
    std::shared_ptr<chat2Data::UserEntity> loadUser(const std::string& userId);
    /** @brief 生成不可连接的 MySQL 配置。 @return 工厂配置。 */
    biteodb::mysql_settings badMysqlSettings();
    /** @brief 生成不可连接的 Redis 配置。 @return 工厂配置。 */
    biteredis::redis_settings badRedisSettings();

    biteodb::mysql_settings _mysqlSettings;  // MySQL 工厂配置。
    biteredis::redis_settings _redisSettings;  // Redis 工厂配置。
    std::shared_ptr<odb::database> _database;  // 使用真实 MySQL 服务的工厂句柄。
    std::shared_ptr<sw::redis::Redis> _redis;  // 使用真实 Redis 服务的工厂句柄。
    std::vector<std::string> _userIds;  // 本用例创建的用户 ID，清理时仅按这些 ID 删除。
    std::vector<std::string> _sessionIds;  // 本用例创建的会话 ID，清理时仅按这些 ID 删除。
    std::vector<std::string> _keys;  // 本用例涉及的完整 Redis 键名。
};

}  // namespace userService::test
