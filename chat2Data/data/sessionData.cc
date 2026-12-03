#include <iterator>
#include <stdexcept>
#include <unordered_map>
#include <vector>

#include <bite_scaffold/json_util.h>
#include <bite_scaffold/log.h>
#include <sw/redis++/queued_redis.h>
#include <mysql/mysqld_error.h>
#include <odb/database.hxx>
#include <odb/exceptions.hxx>
#include <odb/mysql/exceptions.hxx>
#include <odb/transaction.hxx>

#include "errorHandler.h"
#include "sessionData.h"
#include "sessionEntity-odb.hxx"

namespace userService {

using chat2Data::SessionEntity;

SessionData::SessionData(const MysqlConfig& mysqlConfig, const RedisConfig& redisConfig) {
    try {
        //1.使用脚手架工厂初始化 MySQL。
        _database = biteodb::DBFactory::mysql(mysqlConfig);
        //2.使用脚手架工厂初始化 Redis。
        _redis = biteredis::RedisFactory::create(redisConfig);
    } catch (const std::invalid_argument&) {
        ERR("{}", "会话数据连接配置无效");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    } catch (const odb::exception&) {
        ERR("{}", "初始化会话 MySQL 句柄失败");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_MYSQL_ERROR);
    } catch (const sw::redis::Error&) {
        ERR("{}", "初始化会话 Redis 句柄失败");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_REDIS_ERROR);
    }
}

void SessionData::saveSession(const SessionInfo& sessionInfo) {
    if (sessionInfo._sessionId.empty() || sessionInfo._userId.empty()) {
        ERR("{}", "会话 ID 和用户 ID 不能为空");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }

    try {
        //1.开启事务
        odb::transaction trans(_database->begin());

        //2.插入新会话，自增主键由 ODB 回填
        SessionEntity session(sessionInfo._sessionId, sessionInfo._userId);
        _database->persist(session);

        //3.提交事务，缓存由业务层首次读取时回填
        trans.commit();
        INF("会话保存完成: sessionId={}, userId={}", sessionInfo._sessionId, sessionInfo._userId);
    } catch (const odb::mysql::database_exception& error) {
        ERR("保存会话失败: sessionId={}, error={}", sessionInfo._sessionId, error.what());
        // 会话 ID 唯一约束防止重复保存覆盖其他用户的会话。
        if (error.error() == ER_DUP_ENTRY) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_DUPLICATE_DATA);
        }
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_MYSQL_ERROR);
    } catch (const odb::exception& error) {
        ERR("保存会话失败: sessionId={}, error={}", sessionInfo._sessionId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_MYSQL_ERROR);
    }
}

std::optional<SessionInfo> SessionData::getSessionById(const std::string& sessionId) {
    if (sessionId.empty()) {
        ERR("{}", "会话 ID 不能为空");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }

    try {
        //1.开启事务
        odb::transaction trans(_database->begin());

        //2.按会话 ID 查询，参数由 ODB 绑定
        const auto result = _database->query_one<SessionEntity>(odb::query<SessionEntity>::sessionId == sessionId);

        //3.提交查询事务
        trans.commit();

        //4.返回会话信息，未找到时返回空值
        if (result) {
            SessionInfo sessionInfo;
            sessionInfo._sessionId = result->getSessionId();
            sessionInfo._userId = result->getUserId();
            return sessionInfo;
        }
        return std::nullopt;
    } catch (const odb::exception& error) {
        ERR("查询会话失败: sessionId={}, error={}", sessionId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_MYSQL_ERROR);
    }
}

bool SessionData::deleteSession(const std::string& sessionId) {
    if (sessionId.empty()) {
        ERR("{}", "会话 ID 不能为空");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }

    try {
        //1.开启事务
        odb::transaction trans(_database->begin());

        //2.删除指定会话；erase_query 返回行数，0 表示记录已不存在
        const bool deleted = _database->erase_query<SessionEntity>(
            odb::query<SessionEntity>::sessionId == sessionId) != 0;

        //3.提交事务，重复删除正常返回 false
        trans.commit();
        INF("会话删除完成: sessionId={}, deleted={}", sessionId, deleted);
        return deleted;
    } catch (const odb::exception& error) {
        ERR("删除会话失败: sessionId={}, error={}", sessionId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_MYSQL_ERROR);
    }
}

void SessionData::updateSessionCache(const SessionInfo& sessionInfo) {
    try {
        if (sessionInfo._sessionId.empty() || sessionInfo._userId.empty()) {
            ERR("{}", "会话缓存参数无效");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        }

        //1.生成缓存键并组织会话信息
        const std::string key = "session:" + sessionInfo._sessionId;
        Json::Value sessionJson(Json::objectValue);
        sessionJson["sessionId"] = sessionInfo._sessionId;
        sessionJson["userId"] = sessionInfo._userId;

        //2.逐字段序列化，写入 Redis Hash
        // 每个字段独立编码为 JSON 字符串值，读取 Hash 时必须使用相同的解码规则。
        std::unordered_map<std::string, std::string> fields;
        for (const auto& name : sessionJson.getMemberNames()) {
            std::string jsonStr;
            if (!bitejson::serialize(sessionJson[name], &jsonStr)) {
                ERR("{}", "序列化会话缓存失败");
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_JSON_ERROR);
            }
            fields.emplace(name, jsonStr);
        }

        //3.用 Redis 事务替换 Hash，固定 3 天过期。
        // MULTI/EXEC 连续执行这批命令；expire 以秒为单位，只控制缓存寿命。
        auto transaction = _redis->transaction(true);
        transaction.del(key);
        transaction.hset(key, fields.begin(), fields.end());
        transaction.expire(key, SESSION_CACHE_TTL_SECONDS);
        auto replies = transaction.exec();
        // exec 返回后仍读取各条命令的整数回复，使单条命令错误能够按 Redis 异常上报。
        for (std::size_t index = 0; index < replies.size(); ++index) {
            static_cast<void>(replies.get<long long>(index));
        }
        INF("{}", "会话缓存写入完成");
    } catch (const sw::redis::Error&) {
        ERR("{}", "写入会话缓存失败");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_REDIS_ERROR);
    }
}

std::optional<SessionInfo> SessionData::getSessionByIdFromCache(const std::string& sessionId) {
    try {
        if (sessionId.empty()) {
            ERR("{}", "会话 ID 不能为空");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        }
        //1.直接从 Redis 读取 Hash。
        std::unordered_map<std::string, std::string> fields;
        // inserter 将 HGETALL 返回的字段名/值二元组插入容器；此方法只查询 Redis，不回源 DB。
        _redis->hgetall("session:" + sessionId, std::inserter(fields, fields.end()));
        if (fields.empty()) {
            return std::nullopt;
        }

        //2.使用脚手架 JSON 接口反序列化各字段。
        Json::Value sessionJson(Json::objectValue);
        for (const auto& field : fields) {
            std::string error;
            if (!bitejson::unserialize(field.second, &sessionJson[field.first], &error)) {
                ERR("{}", "会话缓存字段不是有效 JSON");
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
            }
        }
        //3.校验字段并转换会话信息
        // 必须确认会话ID与所查缓存键一致，防止把错放的其他会话记录视为当前会话。
        if (sessionJson.size() != 2 || !sessionJson["sessionId"].isString() || !sessionJson["userId"].isString()
            || sessionJson["sessionId"].asString() != sessionId || sessionJson["userId"].asString().empty()) {
            ERR("{}", "会话缓存字段不完整或与会话 ID 不一致");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
        }
        SessionInfo sessionInfo;
        sessionInfo._sessionId = sessionJson["sessionId"].asString();
        sessionInfo._userId = sessionJson["userId"].asString();
        return sessionInfo;
    } catch (const sw::redis::Error&) {
        ERR("{}", "读取会话缓存失败");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_REDIS_ERROR);
    }
}

bool SessionData::deleteSessionFromCache(const std::string& sessionId) {
    try {
        if (sessionId.empty()) {
            ERR("{}", "会话 ID 不能为空");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        }
        //1.只删除指定会话键；0 表示已不存在而非执行失败，真正的命令错误由 catch 转换
        // 同一用户的其他设备会话使用不同的键，不会被本次删除影响。
        return _redis->del("session:" + sessionId) != 0;
    } catch (const sw::redis::Error&) {
        ERR("{}", "删除会话缓存失败");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_REDIS_ERROR);
    }
}

}  // namespace userService
