#pragma once

#include <memory>
#include <optional>
#include <string>

#include "common.h"

namespace userService {

class VerifyCodeData {
public:
    /** @brief 在类内使用 RedisFactory 创建客户端。 @param redisConfig Redis 配置。 */
    explicit VerifyCodeData(const RedisConfig& redisConfig);

    /** @brief 保存新的验证码 JSON，固定 5 分钟过期，拒绝覆盖现有记录。 @param code 验证码信息。 */
    void saveVerifyCode(const VerifyCodeInfo& code);

    /** @brief 获取尚未使用的验证码。 @param codeId 验证码 ID。 @return 不存在、已使用或过期时为空。 */
    std::optional<VerifyCodeInfo> getVerifyCodeById(const std::string& codeId);

    /**
     * @brief 原子标记验证码已使用，保留原 TTL，不物理删除记录。
     * @param codeId 验证码 ID。
     * @return 本次成功标记为 true；已使用、不存在或过期时为 false。
     */
    bool deleteVerifyCode(const std::string& codeId);

private:
    static constexpr int VERIFY_CODE_TTL_SECONDS = 5 * 60;  // 300 秒，5 分钟。

    std::shared_ptr<sw::redis::Redis> _redis;  // 验证码临时存储的 Redis++ 客户端及连接池。
};

}  // namespace userService
