#include <chrono>
#include <stdexcept>

#include <bite_scaffold/json_util.h>
#include <bite_scaffold/log.h>

#include "errorHandler.h"
#include "verifyCodeData.h"

namespace userService {

VerifyCodeData::VerifyCodeData(const RedisConfig& redisConfig) {
    try {
        // 使用脚手架工厂创建 Redis 客户端和连接池。
        _redis = biteredis::RedisFactory::create(redisConfig);
    } catch (const std::invalid_argument&) {
        ERR("{}", "验证码 Redis 连接配置无效");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    } catch (const sw::redis::Error&) {
        ERR("{}", "初始化验证码 Redis 句柄失败");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_REDIS_ERROR);
    }
}

void VerifyCodeData::saveVerifyCode(const VerifyCodeInfo& code) {
    try {
        if (code._codeId.empty() || code._code.empty() || code._email.empty()
            || code._createdAt <= 0 || code._used) {
            ERR("{}", "验证码缓存参数无效");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        }

        // 1. 生成缓存键，组织验证码信息。
        const std::string key = "verifyCode:" + code._codeId;
        Json::Value codeJson;
        codeJson["codeId"] = code._codeId;
        codeJson["code"] = code._code;
        codeJson["email"] = code._email;
        codeJson["createdAt"] = Json::Int64(code._createdAt);
        codeJson["used"] = 0;

        // 2. 使用脚手架接口，将完整记录序列化一次。
        std::string jsonStr;
        if (!bitejson::serialize(codeJson, &jsonStr)) {
            ERR("{}", "序列化验证码缓存失败");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_JSON_ERROR);
        }

        // 3. 写入 JSON 并设置 300 秒过期；NX 保证同一 ID 不会被覆盖。
        if (!_redis->set(key, jsonStr, std::chrono::seconds(VERIFY_CODE_TTL_SECONDS),
                         sw::redis::UpdateType::NOT_EXIST)) {
            ERR("{}", "验证码记录已存在");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_VERIFY_CODE_EXISTS);
        }
        INF("验证码缓存写入完成: codeId={}", code._codeId);
    } catch (const sw::redis::Error& error) {
        ERR("写入验证码缓存失败: {}", error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_REDIS_ERROR);
    }
}

std::optional<VerifyCodeInfo> VerifyCodeData::getVerifyCodeById(const std::string& codeId) {
    try {
        if (codeId.empty()) {
            ERR("{}", "验证码 ID 不能为空");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        }

        // 1. 读取完整 JSON，不存在或过期时返回空。
        const auto jsonStr = _redis->get("verifyCode:" + codeId);
        if (!jsonStr) {
            return std::nullopt;
        }

        // 2. 反序列化并校验记录。
        Json::Value codeJson;
        std::string error;
        if (!bitejson::unserialize(*jsonStr, &codeJson, &error) || !codeJson.isObject()
            || codeJson.size() != 5 || !codeJson["codeId"].isString() || codeJson["codeId"].asString() != codeId
            || !codeJson["code"].isString() || codeJson["code"].asString().empty()
            || !codeJson["email"].isString() || codeJson["email"].asString().empty()
            || !codeJson["createdAt"].isInt64() || codeJson["createdAt"].asInt64() <= 0
            || !codeJson["used"].isInt() || (codeJson["used"].asInt() != 0 && codeJson["used"].asInt() != 1)) {
            ERR("{}", "验证码缓存格式无效");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
        }

        // 3. 已使用的验证码不可再次获取。
        if (codeJson["used"].asInt() == 1) {
            return std::nullopt;
        }
        return VerifyCodeInfo{codeId, codeJson["code"].asString(), codeJson["email"].asString(),
                              codeJson["createdAt"].asInt64(), false};
    } catch (const sw::redis::Error& error) {
        ERR("读取验证码缓存失败: {}", error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_REDIS_ERROR);
    }
}

bool VerifyCodeData::deleteVerifyCode(const std::string& codeId) {
    try {
        // 1. 获取有效验证码，不存在或已使用时直接返回。
        const auto code = getVerifyCodeById(codeId);
        if (!code) {
            return false;
        }

        // 2. 将使用状态改为 1，再序列化完整记录。
        Json::Value codeJson;
        codeJson["codeId"] = code->_codeId;
        codeJson["code"] = code->_code;
        codeJson["email"] = code->_email;
        codeJson["createdAt"] = Json::Int64(code->_createdAt);
        codeJson["used"] = 1;
        std::string jsonStr;
        if (!bitejson::serialize(codeJson, &jsonStr)) {
            ERR("{}", "序列化已使用验证码失败");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_JSON_ERROR);
        }

        // 3. XX 防止重建过期键，KEEPTTL 保留剩余寿命，GET 返回修改前的记录。
        const auto previous = _redis->command<sw::redis::OptionalString>(
            "SET", "verifyCode:" + codeId, jsonStr, "XX", "GET", "KEEPTTL");
        if (!previous) {
            return false;
        }

        // 4. 根据原状态判断本次是否首次标记；并发调用只有一个能拿到 used=0。
        Json::Value previousJson;
        std::string error;
        if (!bitejson::unserialize(*previous, &previousJson, &error) || !previousJson.isObject()
            || !previousJson["used"].isInt()) {
            ERR("{}", "验证码原记录格式无效");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
        }
        return previousJson["used"].asInt() == 0;
    } catch (const sw::redis::Error& error) {
        ERR("标记验证码已使用失败: {}", error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_REDIS_ERROR);
    }
}

}  // namespace userService
