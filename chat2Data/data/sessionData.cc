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

SessionData::SessionData(const MysqlConfig& mysqlConfig, const RedisConfig& redisConfig) {
    try {
        // 1. 使用脚手架工厂初始化 MySQL。
        _database = biteodb::DBFactory::mysql(mysqlConfig);
        // 2. 使用脚手架工厂初始化 Redis。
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

void SessionData::saveSession(const SessionInfo& session) {
    try {
        if (session._sessionId.empty() || session._userId.empty()) {
            ERR("{}", "会话 ID 和用户 ID 不能为空");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        }
        // 1. 实例化 ODB 会话对象。
        chat2Data::SessionEntity entity(session._sessionId, session._userId);
        // 2. 开启事务。SQL: START TRANSACTION;
        odb::transaction transaction(_database->begin());
        // 3. 持久化存储。SQL: INSERT INTO tbl_session (id, sessionId, userId) VALUES (?, ?, ?);
        // 第一个参数由 ODB 处理自增主键，其余两个参数分别为会话 ID 和用户 ID。
        _database->persist(entity);
        // 4. 提交事务。SQL: COMMIT; 异常时事务对象析构会执行 ROLLBACK。
        transaction.commit();
    } catch (const odb::mysql::database_exception& error) {
        if (error.error() == ER_DUP_ENTRY) {
            ERR("{}", "会话 ID 冲突");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_DUPLICATE_DATA);
        }
        ERR("{}", "保存会话失败");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_MYSQL_ERROR);
    } catch (const odb::exception&) {
        ERR("{}", "保存会话失败");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_MYSQL_ERROR);
    }
}

std::optional<SessionInfo> SessionData::getSessionById(const std::string& sessionId) {
    try {
        if (sessionId.empty()) {
            ERR("{}", "会话 ID 不能为空");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        }
        // 1. 开启事务。SQL: START TRANSACTION;
        odb::transaction transaction(_database->begin());
        // 2. 按会话 ID 查询并转换数据，? 为 ODB 绑定的 sessionId。
        // SELECT id, sessionId, userId FROM tbl_session WHERE sessionId = ?;
        const auto entity = _database->query_one<chat2Data::SessionEntity>(
            odb::query<chat2Data::SessionEntity>::sessionId == sessionId);
        std::optional<SessionInfo> result;
        if (entity) {
            result = SessionInfo{entity->getSessionId(), entity->getUserId()};
        }
        // 3. 提交查询事务。SQL: COMMIT;
        transaction.commit();
        return result;
    } catch (const odb::exception&) {
        ERR("{}", "查询会话失败");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_MYSQL_ERROR);
    }
}

bool SessionData::deleteSession(const std::string& sessionId) {
    try {
        if (sessionId.empty()) {
            ERR("{}", "会话 ID 不能为空");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        }
        // 1. 开启事务。SQL: START TRANSACTION;
        odb::transaction transaction(_database->begin());
        // 2. 删除指定记录。SQL: DELETE FROM tbl_session WHERE sessionId = ?;
        const bool deleted = _database->erase_query<chat2Data::SessionEntity>(
            odb::query<chat2Data::SessionEntity>::sessionId == sessionId) != 0;
        // 3. 提交事务。SQL: COMMIT;
        transaction.commit();
        return deleted;
    } catch (const odb::exception&) {
        ERR("{}", "删除会话失败");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_MYSQL_ERROR);
    }
}

void SessionData::updateSessionCache(const SessionInfo& session) {
    try {
        if (session._sessionId.empty() || session._userId.empty()) {
            ERR("{}", "会话缓存参数无效");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        }

        // 1. 生成会话缓存键并组织字段。
        const std::string key = "session:" + session._sessionId;
        Json::Value sessionJson(Json::objectValue);
        sessionJson["sessionId"] = session._sessionId;
        sessionJson["userId"] = session._userId;

        // 2. 调用脚手架 JSON 接口序列化 Hash 字段。
        std::unordered_map<std::string, std::string> fields;
        for (const auto& name : sessionJson.getMemberNames()) {
            std::string jsonStr;
            if (!bitejson::serialize(sessionJson[name], &jsonStr)) {
                ERR("{}", "序列化会话缓存失败");
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_JSON_ERROR);
            }
            fields.emplace(name, jsonStr);
        }

        // 3. 用 Redis 事务替换 Hash，固定 3 天过期。
        auto transaction = _redis->transaction(true);
        transaction.del(key);
        transaction.hset(key, fields.begin(), fields.end());
        transaction.expire(key, SESSION_CACHE_TTL_SECONDS);
        auto replies = transaction.exec();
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
        // 1. 直接从 Redis 读取 Hash。
        std::unordered_map<std::string, std::string> fields;
        _redis->hgetall("session:" + sessionId, std::inserter(fields, fields.end()));
        if (fields.empty()) {
            return std::nullopt;
        }

        // 2. 使用脚手架 JSON 接口反序列化各字段。
        Json::Value json(Json::objectValue);
        for (const auto& field : fields) {
            std::string error;
            if (!bitejson::unserialize(field.second, &json[field.first], &error)) {
                ERR("{}", "会话缓存字段不是有效 JSON");
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
            }
        }
        // 3. 校验字段并转换会话信息。
        if (json.size() != 2 || !json["sessionId"].isString() || !json["userId"].isString()
            || json["sessionId"].asString() != sessionId || json["userId"].asString().empty()) {
            ERR("{}", "会话缓存字段不完整或与会话 ID 不一致");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
        }
        return SessionInfo{json["sessionId"].asString(), json["userId"].asString()};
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
        // 仅删除指定的 Redis 键。
        return _redis->del("session:" + sessionId) != 0;
    } catch (const sw::redis::Error&) {
        ERR("{}", "删除会话缓存失败");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_REDIS_ERROR);
    }
}

}  // namespace userService
