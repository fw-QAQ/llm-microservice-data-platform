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
#include "userData.h"
#include "userEntity-odb.hxx"

namespace userService {
UserData::UserData(const MysqlConfig& mysqlConfig, const RedisConfig& redisConfig) {
    try {
        // 1. 使用脚手架工厂创建 MySQL 句柄和连接池。
        _database = biteodb::DBFactory::mysql(mysqlConfig);
        // 2. 使用脚手架工厂创建 Redis 客户端和连接池。
        _redis = biteredis::RedisFactory::create(redisConfig);
    } catch (const std::invalid_argument&) {
        ERR("{}", "用户数据连接配置无效");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    } catch (const odb::exception&) {
        ERR("{}", "初始化用户 MySQL 句柄失败");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_MYSQL_ERROR);
    } catch (const sw::redis::Error&) {
        ERR("{}", "初始化用户 Redis 句柄失败");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_REDIS_ERROR);
    }
}

void UserData::saveUser(const UserInfo& user) {
    try {
        if (user._userId.empty() || user._nickname.empty() || user._email.empty()
            || user._password.empty()) {
            ERR("{}", "用户必填字段不能为空");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        }
        if (user._status != UserStatus::OFFLINE && user._status != UserStatus::ONLINE) {
            ERR("{}", "用户在线状态无效");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        }
        // 1. 实例化 ODB 用户对象，密码已经由调用方处理。
        chat2Data::UserEntity entity(user._userId, user._nickname, user._email, user._password);
        entity.setStatus(user._status);
        // 2. 开启事务。SQL: START TRANSACTION;
        odb::transaction transaction(_database->begin());
        // 3. 持久化存储。以下 SQL 模板来自生成代码，? 由 ODB 绑定。
        // INSERT INTO tbl_user (id, userId, nickname, email, password, status)
        // VALUES (?, ?, ?, ?, ?, ?);
        // 第一个参数由 ODB 处理自增主键，其余依次对应用户对象的五个业务字段。
        _database->persist(entity);
        // 4. 提交事务。SQL: COMMIT; 异常时事务对象析构会执行 ROLLBACK。
        transaction.commit();
    } catch (const odb::mysql::database_exception& error) {
        if (error.error() == ER_DUP_ENTRY) {
            ERR("{}", "用户唯一字段冲突");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_DUPLICATE_DATA);
        }
        ERR("{}", "保存用户失败");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_MYSQL_ERROR);
    } catch (const odb::exception&) {
        ERR("{}", "保存用户失败");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_MYSQL_ERROR);
    }
}

std::optional<UserInfo> UserData::findUser(const std::string& value, Lookup lookup) {
    try {
        if (value.empty()) {
            ERR("{}", "用户查询值不能为空");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        }
        // 1. 使用 ODB 绑定查询值，选择用户 ID、昵称或邮箱条件。
        using Query = odb::query<chat2Data::UserEntity>;
        Query query = Query::userId == value;
        if (lookup == Lookup::NICKNAME) {
            query = Query::nickname == value;
        } else if (lookup == Lookup::EMAIL) {
            query = Query::email == value;
        }

        // 2. 开启事务。SQL: START TRANSACTION;
        odb::transaction transaction(_database->begin());
        // 3. 查询用户并转换为业务数据；按 lookup 选用下列一种等价 SQL。
        // SELECT id, userId, nickname, email, password, status FROM tbl_user WHERE userId = ?;
        // SELECT id, userId, nickname, email, password, status FROM tbl_user WHERE nickname = ?;
        // SELECT id, userId, nickname, email, password, status FROM tbl_user WHERE email = ?;
        const auto entity = _database->query_one<chat2Data::UserEntity>(query);
        std::optional<UserInfo> result;
        if (entity) {
            result = UserInfo{entity->getUserId(), entity->getNickname(), entity->getEmail(),
                              entity->getPassword(), entity->getStatus()};
        }
        // 4. 提交查询事务。SQL: COMMIT;
        transaction.commit();
        return result;
    } catch (const odb::exception&) {
        ERR("{}", "查询用户失败");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_MYSQL_ERROR);
    }
}

void UserData::updateUserCache(const UserInfo& user) {
    try {
        if (user._userId.empty() || user._nickname.empty() || user._email.empty()
            || user._password.empty()) {
            ERR("{}", "用户缓存参数无效");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        }

        if (user._status != UserStatus::OFFLINE && user._status != UserStatus::ONLINE) {
            ERR("{}", "用户在线状态无效");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        }

        // 1. 生成三个缓存键。
        const std::vector<std::string> keys{"user:" + user._userId, "user:nickname:" + user._nickname,
                                           "user:email:" + user._email};

        // 2. 组织用户信息。
        Json::Value userJson(Json::objectValue);
        userJson["userId"] = user._userId;
        userJson["nickname"] = user._nickname;
        userJson["password"] = user._password;
        userJson["email"] = user._email;
        userJson["status"] = static_cast<int>(user._status);

        // 3. 调用脚手架接口，将每个 Hash 字段序列化为 JSON。
        std::unordered_map<std::string, std::string> fields;
        for (const auto& name : userJson.getMemberNames()) {
            std::string jsonStr;
            if (!bitejson::serialize(userJson[name], &jsonStr)) {
                ERR("{}", "序列化用户缓存失败");
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_JSON_ERROR);
            }
            fields.emplace(name, jsonStr);
        }

        // 4. 在 Redis 事务中替换三个 Hash，并设置固定 1 小时的 TTL。
        auto transaction = _redis->transaction(true);
        for (const auto& key : keys) {
            transaction.del(key);
            transaction.hset(key, fields.begin(), fields.end());
            transaction.expire(key, USER_CACHE_TTL_SECONDS);
        }
        auto replies = transaction.exec();
        // 检查每条命令的结果，不能将服务端报错当作写入成功。
        for (std::size_t index = 0; index < replies.size(); ++index) {
            static_cast<void>(replies.get<long long>(index));
        }
        INF("{}", "用户缓存写入完成");
    } catch (const sw::redis::Error&) {
        ERR("{}", "写入用户缓存失败");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_REDIS_ERROR);
    }
}

std::optional<UserInfo> UserData::readUserCache(const std::string& value, Lookup lookup) {
    try {
        if (value.empty()) {
            ERR("{}", "用户查询值不能为空");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        }
        // 1. 确定 Redis 查询键。
        std::string key = "user:" + value;
        if (lookup == Lookup::NICKNAME) {
            key = "user:nickname:" + value;
        } else if (lookup == Lookup::EMAIL) {
            key = "user:email:" + value;
        }
        // 2. 直接从 Redis 读取 Hash。
        std::unordered_map<std::string, std::string> fields;
        _redis->hgetall(key, std::inserter(fields, fields.end()));
        if (fields.empty()) {
            return std::nullopt;
        }

        // 3. 使用脚手架 JSON 接口反序列化各字段。
        Json::Value json(Json::objectValue);
        for (const auto& field : fields) {
            std::string error;
            if (!bitejson::unserialize(field.second, &json[field.first], &error)) {
                ERR("{}", "用户缓存字段不是有效 JSON");
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
            }
        }
        // 4. 校验字段并转换用户信息。
        if (json.size() != 5 || !json["userId"].isString() || !json["nickname"].isString()
            || !json["email"].isString() || !json["password"].isString() || !json["status"].isInt()
            || (json["status"].asInt() != static_cast<int>(UserStatus::OFFLINE)
                && json["status"].asInt() != static_cast<int>(UserStatus::ONLINE))) {
            ERR("{}", "用户缓存字段不完整或类型错误");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
        }
        UserInfo user{json["userId"].asString(), json["nickname"].asString(), json["email"].asString(),
                      json["password"].asString(), static_cast<UserStatus>(json["status"].asInt())};
        if (user._userId.empty() || user._nickname.empty() || user._email.empty() || user._password.empty()
            || (lookup == Lookup::USER_ID && user._userId != value)
            || (lookup == Lookup::NICKNAME && user._nickname != value)
            || (lookup == Lookup::EMAIL && user._email != value)) {
            ERR("{}", "用户缓存与查询索引不一致");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
        }
        return user;
    } catch (const sw::redis::Error&) {
        ERR("{}", "读取用户缓存失败");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_REDIS_ERROR);
    }
}

std::optional<UserInfo> UserData::getUserById(const std::string& userId) {
    return findUser(userId, Lookup::USER_ID);
}

std::optional<UserInfo> UserData::getUserByNickname(const std::string& nickname) {
    return findUser(nickname, Lookup::NICKNAME);
}

std::optional<UserInfo> UserData::getUserByEmail(const std::string& email) {
    return findUser(email, Lookup::EMAIL);
}

bool UserData::isNicknameExists(const std::string& nickname) {
    return getUserByNickname(nickname).has_value();
}

bool UserData::isEmailExists(const std::string& email) {
    return getUserByEmail(email).has_value();
}

std::optional<UserInfo> UserData::getUserByIdFromCache(const std::string& userId) {
    return readUserCache(userId, Lookup::USER_ID);
}

std::optional<UserInfo> UserData::getUserByNicknameFromCache(const std::string& nickname) {
    return readUserCache(nickname, Lookup::NICKNAME);
}

std::optional<UserInfo> UserData::getUserByEmailFromCache(const std::string& email) {
    return readUserCache(email, Lookup::EMAIL);
}

}  // namespace userService
