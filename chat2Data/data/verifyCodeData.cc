#include <chrono>
#include <stdexcept>
#include <utility>

#include <bite_scaffold/json_util.h>
#include <bite_scaffold/log.h>

#include "errorHandler.h"
#include "verifyCodeData.h"

namespace userService {

VerifyCodeData::VerifyCodeData(std::shared_ptr<sw::redis::Redis> redis) : _redis(std::move(redis)) {
    //1.保存构建器注入的共享 Redis 客户端，空句柄属于组装参数错误
    if (!_redis) {
        ERR("{}", "验证码数据 Redis 句柄不能为空");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }
}

void VerifyCodeData::saveVerifyCode(const VerifyCodeInfo& codeInfo) {
    // 这里只保存记录；六位数字正文、邮箱格式及 UUID 由业务层构造和校验。
    try {
        if (codeInfo._codeId.empty() || codeInfo._code.empty() || codeInfo._email.empty()
            || codeInfo._createdAt <= 0) {
            ERR("{}", "验证码缓存参数无效");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        }

        //1.生成缓存键，组织验证码信息。
        const std::string key = "verifyCode:" + codeInfo._codeId;
        Json::Value codeJson(Json::objectValue);
        codeJson["codeId"] = codeInfo._codeId;
        codeJson["code"] = codeInfo._code;
        codeJson["email"] = codeInfo._email;
        // Int64 保留 Unix 秒级时间戳的 64 位整数类型，避免转成字符串或缩窄为 32 位整数。
        codeJson["createdAt"] = Json::Int64(codeInfo._createdAt);

        //2.使用脚手架接口，将完整记录序列化一次。
        std::string jsonStr;
        if (!bitejson::serialize(codeJson, &jsonStr)) {
            ERR("{}", "序列化验证码缓存失败");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_JSON_ERROR);
        }

        //3.用 SET NX 同时写入 JSON 与 300 秒 TTL，重复 ID 不覆盖也不续期
        // 验证码使用字符串保存完整 JSON，与用户、会话的 Hash 缓存不同。
        if (!_redis->set(key, jsonStr, std::chrono::seconds(VERIFY_CODE_TTL_SECONDS),
                         sw::redis::UpdateType::NOT_EXIST)) {
            ERR("{}", "验证码记录已存在");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_VERIFY_CODE_EXISTS);
        }
        INF("验证码缓存写入完成: codeId={}", codeInfo._codeId);
    } catch (const sw::redis::Error& error) {
        ERR("写入验证码缓存失败: {}", error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_REDIS_ERROR);
    }
}

std::optional<VerifyCodeInfo> VerifyCodeData::getVerifyCodeById(const std::string& codeId) {
    if (codeId.empty()) {
        ERR("{}", "验证码 ID 不能为空");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }

    try {
        //1.读取验证码记录，不存在或缓存已过期时返回空值
        const std::string key = "verifyCode:" + codeId;
        const auto jsonStr = _redis->get(key);
        if (!jsonStr) {
            return std::nullopt;
        }

        //2.反序列化并检查字段类型，格式损坏不能视作缓存未命中
        Json::Value codeJson;
        std::string error;
        if (!bitejson::unserialize(*jsonStr, &codeJson, &error) || !codeJson.isObject()
            || codeJson.size() != 4 || !codeJson["codeId"].isString() || !codeJson["code"].isString()
            || !codeJson["email"].isString() || !codeJson["createdAt"].isInt64()) {
            ERR("{}", "验证码缓存格式无效");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
        }

        //3.校验 ID 绑定和必填值，createdAt 单位为 Unix 秒
        if (codeJson["codeId"].asString() != codeId || codeJson["code"].asString().empty()
            || codeJson["email"].asString().empty() || codeJson["createdAt"].asInt64() <= 0) {
            ERR("{}", "验证码缓存格式无效");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
        }

        //4.逐字段构造验证码，五分钟有效期由业务层结合 createdAt 再校验
        VerifyCodeInfo codeInfo;
        codeInfo._codeId = codeId;
        codeInfo._code = codeJson["code"].asString();
        codeInfo._email = codeJson["email"].asString();
        codeInfo._createdAt = codeJson["createdAt"].asInt64();
        return codeInfo;
    } catch (const sw::redis::Error& error) {
        ERR("读取验证码缓存失败: codeId={}, error={}", codeId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_REDIS_ERROR);
    }
}

bool VerifyCodeData::deleteVerifyCode(const std::string& codeId) {
    try {
        //1.校验验证码 ID，拒绝无效参数后再访问 Redis
        if (codeId.empty()) {
            ERR("{}", "验证码 ID 不能为空");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        }

        //2.生成键并调用专用删除接口；返回实际删除数量，并发消费同一个键时只有一次能返回 1
        const std::string key = "verifyCode:" + codeId;
        const bool deleted = _redis->del(key) == 1;
        if (deleted) {
            INF("验证码缓存删除完成: codeId={}", codeId);
        }
        return deleted;
    } catch (const sw::redis::Error& error) {
        ERR("删除验证码缓存失败: codeId={}, error={}", codeId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_REDIS_ERROR);
    }
}

}  // namespace userService
