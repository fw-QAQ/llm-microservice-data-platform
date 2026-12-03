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

void VerifyCodeData::saveVerifyCode(const VerifyCodeInfo& codeInfo) {
    // 这里只保存记录；六位数字正文、邮箱格式及 UUID 由业务层构造和校验。
    try {
        if (codeInfo._codeId.empty() || codeInfo._code.empty() || codeInfo._email.empty()
            || codeInfo._createdAt <= 0 || codeInfo._used) {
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
        codeJson["used"] = 0;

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
            || codeJson.size() != 5 || !codeJson["codeId"].isString() || !codeJson["code"].isString()
            || !codeJson["email"].isString() || !codeJson["createdAt"].isInt64() || !codeJson["used"].isInt()) {
            ERR("{}", "验证码缓存格式无效");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
        }

        //3.校验 ID 绑定、必填值和使用状态，createdAt 单位为 Unix 秒
        if (codeJson["codeId"].asString() != codeId || codeJson["code"].asString().empty()
            || codeJson["email"].asString().empty() || codeJson["createdAt"].asInt64() <= 0
            || (codeJson["used"].asInt() != 0 && codeJson["used"].asInt() != 1)) {
            ERR("{}", "验证码缓存格式无效");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
        }
        if (codeJson["used"].asInt() == 1) {
            return std::nullopt;
        }

        //4.逐字段构造未使用的验证码，五分钟有效期由业务层结合 createdAt 再校验
        VerifyCodeInfo codeInfo;
        codeInfo._codeId = codeId;
        codeInfo._code = codeJson["code"].asString();
        codeInfo._email = codeJson["email"].asString();
        codeInfo._createdAt = codeJson["createdAt"].asInt64();
        codeInfo._used = false;
        return codeInfo;
    } catch (const sw::redis::Error& error) {
        ERR("读取验证码缓存失败: codeId={}, error={}", codeId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_REDIS_ERROR);
    }
}

bool VerifyCodeData::deleteVerifyCode(const std::string& codeId) {
    try {
        //1.获取有效验证码，不存在或已使用时直接返回。
        const auto codeInfo = getVerifyCodeById(codeId);
        if (!codeInfo) {
            return false;
        }

        //2.将使用状态改为 1，再序列化完整记录。
        Json::Value codeJson(Json::objectValue);
        codeJson["codeId"] = codeInfo->_codeId;
        codeJson["code"] = codeInfo->_code;
        codeJson["email"] = codeInfo->_email;
        codeJson["createdAt"] = Json::Int64(codeInfo->_createdAt);
        codeJson["used"] = 1;
        std::string jsonStr;
        if (!bitejson::serialize(codeJson, &jsonStr)) {
            ERR("{}", "序列化已使用验证码失败");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_JSON_ERROR);
        }

        //3.用一条 SET 原子替换使用状态，同时取得替换前的记录
        // XX 防止重建过期键，KEEPTTL 保留剩余寿命，GET 返回修改前的记录。
        // command<OptionalString> 按可空字符串解析回复；空值表示执行时该键已经不存在。
        const auto previous = _redis->command<sw::redis::OptionalString>(
            "SET", "verifyCode:" + codeId, jsonStr, "XX", "GET", "KEEPTTL");
        if (!previous) {
            return false;
        }

        //4.根据命令返回的原状态判断本次是否首次消费
        // 不能仅凭前面读取的 used=0 就宣布成功；并发 SET 中只有一个调用能取得 used=0 的旧值。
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
