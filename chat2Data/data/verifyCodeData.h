#pragma once

#include <memory>
#include <optional>
#include <string>

#include "common.h"

namespace sw {
namespace redis { class Redis; }
}

namespace userService {

// 业务字段由 UserBusiness 入口校验；数据接口接收已校验参数，按本项目统一写入的缓存格式读写。

// 验证码仅保存在 Redis，整条记录编码为 JSON 字符串；邮箱格式、正文和登录流程由业务层校验。
class VerifyCodeData {
public:
    /**
     * @brief 保存构建器统一创建的共享 Redis 客户端。
     * @param redis 非空客户端，与用户、会话数据层共享同一连接池。
     * @throws chat2Data::Chat2DataException 句柄为空时报 USER_INVALID_ARGUMENT。
     */
    explicit VerifyCodeData(std::shared_ptr<sw::redis::Redis> redis);

    /**
     * @brief 保存新的验证码 JSON，固定五分钟过期，拒绝覆盖相同 ID 的现存记录。
     * @param codeInfo ID、正文、绑定邮箱及 Unix 秒级创建时间组成的完整记录。
     * @throws chat2Data::Chat2DataException 记录已存在、JSON 编码或 Redis 操作失败。
     * @note Redis 键为 verifyCode:验证码ID，重复保存不会覆盖正文或延长原记录 TTL。
     */
    void saveVerifyCode(const VerifyCodeInfo& codeInfo);

    /**
     * @brief 获取 Redis 中仍存在的验证码记录，不消费或延长有效期。
     * @param codeId 非空验证码 ID。
     * @return 验证码记录；不存在、缓存过期或已被删除时返回空值。
     * @throws chat2Data::Chat2DataException JSON 解析失败或 Redis 操作失败。
     * @note 业务层还需根据 createdAt 的 Unix 秒时间校验五分钟有效期。
     */
    std::optional<VerifyCodeInfo> getVerifyCodeById(const std::string& codeId);

    /**
     * @brief 使用 Redis++ 的 del 接口原子删除验证码缓存。
     * @param codeId 验证码 ID。
     * @return 删除了一条记录时为 true；不存在、过期或已经被其他请求删除时为 false。
     * @throws chat2Data::Chat2DataException Redis 操作失败。
     * @note 不读取或解析待删除的记录。业务层须先校验邮箱、正文和有效期，只有删除成功才能继续登录。
     */
    bool deleteVerifyCode(const std::string& codeId);

private:
    static constexpr int VERIFY_CODE_TTL_SECONDS = 5 * 60;  // 300 秒，5 分钟。

    std::shared_ptr<sw::redis::Redis> _redis;  // 构建器注入的共享 Redis++ 客户端及连接池。
};

}  // namespace userService
