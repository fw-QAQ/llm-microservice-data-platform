#pragma once

#include <memory>
#include <optional>
#include <string>

#include "common.h"

namespace userService {

// 验证码仅保存在 Redis，整条记录编码为 JSON 字符串；邮箱格式、正文和登录流程由业务层校验。
class VerifyCodeData {
public:
    /** @brief 在类内使用 RedisFactory 创建客户端。 @param redisConfig Redis 配置。 */
    explicit VerifyCodeData(const RedisConfig& redisConfig);

    /**
     * @brief 保存新的验证码 JSON，固定五分钟过期，拒绝覆盖相同 ID 的现存记录。
     * @param codeInfo ID、正文、绑定邮箱、Unix 秒级创建时间和未使用状态组成的完整记录。
     * @throws chat2Data::Chat2DataException 参数无效、记录已存在、JSON 编码或 Redis 操作失败。
     * @note Redis 键为 verifyCode:验证码ID，重复保存不会覆盖正文或延长原记录 TTL。
     */
    void saveVerifyCode(const VerifyCodeInfo& codeInfo);

    /**
     * @brief 获取尚未使用的验证码记录。
     * @param codeId 非空验证码 ID。
     * @return 验证码记录；不存在、缓存过期或已使用时返回空值。
     * @throws chat2Data::Chat2DataException 参数无效、缓存内容损坏或 Redis 操作失败。
     * @note 业务层还需根据 createdAt 的 Unix 秒时间校验五分钟有效期。
     */
    std::optional<VerifyCodeInfo> getVerifyCodeById(const std::string& codeId);

    /**
     * @brief 原子标记验证码已使用，保留原 TTL，不物理删除记录。
     * @param codeId 验证码 ID。
     * @return 本次首次成功标记为 true；已使用、不存在或过期时为 false。
     * @throws chat2Data::Chat2DataException 参数无效、缓存内容损坏或 Redis 操作失败。
     * @note 并发判定依据原子 SET 返回的修改前状态，不能用调用前的普通读取结果代替。
     *       函数名中的 delete 表示业务消费，不物理删除该键；记录由原有 TTL 最终清理。
     */
    bool deleteVerifyCode(const std::string& codeId);

private:
    static constexpr int VERIFY_CODE_TTL_SECONDS = 5 * 60;  // 300 秒，5 分钟。

    std::shared_ptr<sw::redis::Redis> _redis;  // 验证码临时存储的 Redis++ 客户端及连接池。
};

}  // namespace userService
