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
#include "sessionEntity-odb.hxx"
#include "userEntity-odb.hxx"

namespace userService {

using chat2Data::SessionEntity;
using chat2Data::UserEntity;

UserData::UserData(const MysqlConfig& mysqlConfig, const RedisConfig& redisConfig) {
    try {
        //1.使用脚手架工厂创建 MySQL 句柄和连接池。
        _database = biteodb::DBFactory::mysql(mysqlConfig);
        //2.使用脚手架工厂创建 Redis 客户端和连接池。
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

void UserData::saveUser(const UserInfo& userInfo, bool syncSessionStatus) {
    if (userInfo._userId.empty() || userInfo._nickname.empty() || userInfo._email.empty()
        || userInfo._password.empty()) {
        ERR("{}", "用户必填字段不能为空");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }
    if (userInfo._status != UserStatus::OFFLINE && userInfo._status != UserStatus::ONLINE) {
        ERR("{}", "用户在线状态无效");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }

    try {
        //1.开启事务
        odb::transaction trans(_database->begin());

        // 状态同步只修改已有用户的在线状态，保留当前数据库资料。
        if (syncSessionStatus) {
            auto existingUser = _database->query_one<UserEntity>(
                (odb::query<UserEntity>::userId == userInfo._userId) + " FOR UPDATE");
            if (!existingUser) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_NOT_FOUND);
            }
            // LIMIT 1 只检查是否还有设备会话；行锁持有至提交，避免并发退出覆盖最新状态。
            const auto session = _database->query_one<SessionEntity>(
                (odb::query<SessionEntity>::userId == userInfo._userId) + " LIMIT 1");
            existingUser->setStatus(session ? UserStatus::ONLINE : UserStatus::OFFLINE);
            _database->update(*existingUser);
            trans.commit();
            INF("用户在线状态同步完成: userId={}", userInfo._userId);
            return;
        }

        //2.查询用户是否已存在，query_one 未找到时返回空指针，查询参数由 ODB 绑定
        auto existingUser = _database->query_one<UserEntity>(
            odb::query<UserEntity>::userId == userInfo._userId);

        //3.存在则更新，不存在则插入
        if (existingUser) {
            existingUser->setNickname(userInfo._nickname);
            existingUser->setEmail(userInfo._email);
            existingUser->setPassword(userInfo._password);
            existingUser->setStatus(userInfo._status);
            _database->update(*existingUser);
        } else {
            UserEntity user(userInfo._userId, userInfo._nickname, userInfo._email, userInfo._password);
            user.setStatus(userInfo._status);
            _database->persist(user);
        }

        //4.提交事务；提交失败时由事务对象回滚，成功后再记录日志
        trans.commit();
        INF("用户信息保存完成: userId={}, nickname={}, action={}",
            userInfo._userId, userInfo._nickname, existingUser ? "update" : "insert");
    } catch (const odb::mysql::database_exception& error) {
        ERR("保存用户失败: userId={}, error={}", userInfo._userId, error.what());
        // 唯一约束冲突单独报告，供业务层区分重复注册和后端故障。
        if (error.error() == ER_DUP_ENTRY) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_DUPLICATE_DATA);
        }
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_MYSQL_ERROR);
    } catch (const odb::exception& error) {
        ERR("保存用户失败: userId={}, error={}", userInfo._userId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_MYSQL_ERROR);
    }
}

std::optional<UserInfo> UserData::getUserById(const std::string& userId) {
    if (userId.empty()) {
        ERR("{}", "用户查询值不能为空");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }

    try {
        //1.开启事务
        odb::transaction trans(_database->begin());

        //2.按用户 ID 查询用户，参数由 ODB 绑定
        const auto result = _database->query_one<UserEntity>(odb::query<UserEntity>::userId == userId);

        //3.提交查询事务
        trans.commit();

        //4.返回用户信息，未找到时返回空值
        if (result) {
            UserInfo userInfo;
            userInfo._userId = result->getUserId();
            userInfo._nickname = result->getNickname();
            userInfo._email = result->getEmail();
            userInfo._password = result->getPassword();
            userInfo._status = result->getStatus();
            INF("通过用户 ID 查询用户成功: userId={}", userInfo._userId);
            return userInfo;
        }
        WRN("通过用户 ID 未找到用户: userId={}", userId);
        return std::nullopt;
    } catch (const odb::exception& error) {
        ERR("通过用户 ID 查询用户失败: userId={}, error={}", userId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_MYSQL_ERROR);
    }
}

std::optional<UserInfo> UserData::getUserByNickname(const std::string& nickname) {
    if (nickname.empty()) {
        ERR("{}", "用户查询值不能为空");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }

    try {
        //1.开启事务
        odb::transaction trans(_database->begin());

        //2.按昵称查询用户，参数由 ODB 绑定
        const auto result = _database->query_one<UserEntity>(odb::query<UserEntity>::nickname == nickname);

        //3.提交查询事务
        trans.commit();

        //4.返回用户信息，未找到时返回空值
        if (result) {
            UserInfo userInfo;
            userInfo._userId = result->getUserId();
            userInfo._nickname = result->getNickname();
            userInfo._email = result->getEmail();
            userInfo._password = result->getPassword();
            userInfo._status = result->getStatus();
            INF("通过昵称查询用户成功: userId={}", userInfo._userId);
            return userInfo;
        }
        WRN("通过昵称未找到用户: nickname={}", nickname);
        return std::nullopt;
    } catch (const odb::exception& error) {
        ERR("通过昵称查询用户失败: nickname={}, error={}", nickname, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_MYSQL_ERROR);
    }
}

std::optional<UserInfo> UserData::getUserByEmail(const std::string& email) {
    if (email.empty()) {
        ERR("{}", "用户查询值不能为空");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }

    try {
        //1.开启事务
        odb::transaction trans(_database->begin());

        //2.按邮箱查询用户，参数由 ODB 绑定
        const auto result = _database->query_one<UserEntity>(odb::query<UserEntity>::email == email);

        //3.提交查询事务
        trans.commit();

        //4.返回用户信息，未找到时返回空值
        if (result) {
            UserInfo userInfo;
            userInfo._userId = result->getUserId();
            userInfo._nickname = result->getNickname();
            userInfo._email = result->getEmail();
            userInfo._password = result->getPassword();
            userInfo._status = result->getStatus();
            INF("通过邮箱查询用户成功: userId={}", userInfo._userId);
            return userInfo;
        }
        WRN("通过邮箱未找到用户: email={}", email);
        return std::nullopt;
    } catch (const odb::exception& error) {
        ERR("通过邮箱查询用户失败: email={}, error={}", email, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_MYSQL_ERROR);
    }
}

bool UserData::isNicknameExists(const std::string& nickname) {
    return getUserByNickname(nickname).has_value();
}

bool UserData::isEmailExists(const std::string& email) {
    return getUserByEmail(email).has_value();
}

void UserData::updateUserCache(const UserInfo& userInfo) {
    try {
        if (userInfo._userId.empty() || userInfo._nickname.empty() || userInfo._email.empty()
            || userInfo._password.empty()) {
            ERR("{}", "用户缓存参数无效");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        }

        if (userInfo._status != UserStatus::OFFLINE && userInfo._status != UserStatus::ONLINE) {
            ERR("{}", "用户在线状态无效");
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        }

        //1.生成 ID、昵称和邮箱三个查询入口，三个 Hash 都保存完整用户信息
        const std::vector<std::string> keys{"user:" + userInfo._userId, "user:nickname:" + userInfo._nickname,
                                           "user:email:" + userInfo._email};

        //2.组织用户信息。
        // objectValue 指定对象类型；status 使用整数存储，与数据库枚举值保持一致。
        Json::Value userJson(Json::objectValue);
        userJson["userId"] = userInfo._userId;
        userJson["nickname"] = userInfo._nickname;
        userJson["password"] = userInfo._password;
        userJson["email"] = userInfo._email;
        userJson["status"] = static_cast<int>(userInfo._status);

        //3.调用脚手架接口，将每个 Hash 字段序列化为 JSON。
        // Redis Hash 的值是字符串，字符串字段也编码为 JSON 文本，读取时必须逐字段反序列化。
        std::unordered_map<std::string, std::string> fields;
        for (const auto& name : userJson.getMemberNames()) {
            std::string jsonStr;
            if (!bitejson::serialize(userJson[name], &jsonStr)) {
                ERR("{}", "序列化用户缓存失败");
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_JSON_ERROR);
            }
            fields.emplace(name, jsonStr);
        }

        //4.在 Redis 事务中替换三个 Hash，并设置固定 1 小时的 TTL。
        // true 表示流水提交；Redis MULTI/EXEC 将这批命令连续执行，DEL 避免残留上一版本字段。
        // 事务执行时的单条命令错误不会自动回滚之前的命令，因此下方仍逐条检查回复。
        auto transaction = _redis->transaction(true);
        for (const auto& key : keys) {
            transaction.del(key);
            transaction.hset(key, fields.begin(), fields.end());
            // expire 的时间单位是秒；每个索引都设置一小时 TTL，避免某个入口永久保留旧状态。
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

std::optional<UserInfo> UserData::getUserByIdFromCache(const std::string& userId) {
    if (userId.empty()) {
        ERR("{}", "用户查询值不能为空");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }

    //1.生成当前查询入口的缓存键
    const std::string key = "user:" + userId;
    try {
        //2.读取完整 Hash，未命中时直接返回空值
        std::unordered_map<std::string, std::string> fields;
        // hgetall 把字段和值写入迭代器；这里只读取 Redis，不查询数据库。
        _redis->hgetall(key, std::inserter(fields, fields.end()));
        if (fields.empty()) {
            return std::nullopt;
        }

        //3.逐字段反序列化，损坏的 JSON 按缓存格式错误处理
        Json::Value userJson(Json::objectValue);
        for (const auto& field : fields) {
            std::string error;
            if (!bitejson::unserialize(field.second, &userJson[field.first], &error)) {
                ERR("用户缓存字段不是有效 JSON: key={}", key);
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
            }
        }

        //4.校验字段类型和状态，避免 JSON 默认转换掩盖损坏的数据
        if (userJson.size() != 5 || !userJson["userId"].isString() || !userJson["nickname"].isString()
            || !userJson["email"].isString() || !userJson["password"].isString() || !userJson["status"].isInt()
            || (userJson["status"].asInt() != static_cast<int>(UserStatus::OFFLINE)
                && userJson["status"].asInt() != static_cast<int>(UserStatus::ONLINE))) {
            ERR("用户缓存字段不完整或类型错误: key={}", key);
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
        }

        //5.逐字段构造用户信息
        UserInfo userInfo;
        userInfo._userId = userJson["userId"].asString();
        userInfo._nickname = userJson["nickname"].asString();
        userInfo._email = userJson["email"].asString();
        userInfo._password = userJson["password"].asString();
        userInfo._status = static_cast<UserStatus>(userJson["status"].asInt());

        //6.校验必填值及当前索引，拒绝放在其他用户键下的完整记录
        if (userInfo._userId.empty() || userInfo._nickname.empty() || userInfo._email.empty()
            || userInfo._password.empty() || userInfo._userId != userId) {
            ERR("用户缓存与查询索引不一致: key={}", key);
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
        }
        return userInfo;
    } catch (const sw::redis::Error& error) {
        ERR("读取用户缓存失败: key={}, error={}", key, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_REDIS_ERROR);
    }
}

std::optional<UserInfo> UserData::getUserByNicknameFromCache(const std::string& nickname) {
    if (nickname.empty()) {
        ERR("{}", "用户查询值不能为空");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }

    //1.生成当前查询入口的缓存键
    const std::string key = "user:nickname:" + nickname;
    try {
        //2.读取完整 Hash，未命中时直接返回空值
        std::unordered_map<std::string, std::string> fields;
        // hgetall 把字段和值写入迭代器；这里只读取 Redis，不查询数据库。
        _redis->hgetall(key, std::inserter(fields, fields.end()));
        if (fields.empty()) {
            return std::nullopt;
        }

        //3.逐字段反序列化，损坏的 JSON 按缓存格式错误处理
        Json::Value userJson(Json::objectValue);
        for (const auto& field : fields) {
            std::string error;
            if (!bitejson::unserialize(field.second, &userJson[field.first], &error)) {
                ERR("用户缓存字段不是有效 JSON: key={}", key);
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
            }
        }

        //4.校验字段类型和状态，避免 JSON 默认转换掩盖损坏的数据
        if (userJson.size() != 5 || !userJson["userId"].isString() || !userJson["nickname"].isString()
            || !userJson["email"].isString() || !userJson["password"].isString() || !userJson["status"].isInt()
            || (userJson["status"].asInt() != static_cast<int>(UserStatus::OFFLINE)
                && userJson["status"].asInt() != static_cast<int>(UserStatus::ONLINE))) {
            ERR("用户缓存字段不完整或类型错误: key={}", key);
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
        }

        //5.逐字段构造用户信息
        UserInfo userInfo;
        userInfo._userId = userJson["userId"].asString();
        userInfo._nickname = userJson["nickname"].asString();
        userInfo._email = userJson["email"].asString();
        userInfo._password = userJson["password"].asString();
        userInfo._status = static_cast<UserStatus>(userJson["status"].asInt());

        //6.校验必填值及当前索引，拒绝放在其他用户键下的完整记录
        if (userInfo._userId.empty() || userInfo._nickname.empty() || userInfo._email.empty()
            || userInfo._password.empty() || userInfo._nickname != nickname) {
            ERR("用户缓存与查询索引不一致: key={}", key);
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
        }
        return userInfo;
    } catch (const sw::redis::Error& error) {
        ERR("读取用户缓存失败: key={}, error={}", key, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_REDIS_ERROR);
    }
}

std::optional<UserInfo> UserData::getUserByEmailFromCache(const std::string& email) {
    if (email.empty()) {
        ERR("{}", "用户查询值不能为空");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }

    //1.生成当前查询入口的缓存键
    const std::string key = "user:email:" + email;
    try {
        //2.读取完整 Hash，未命中时直接返回空值
        std::unordered_map<std::string, std::string> fields;
        // hgetall 把字段和值写入迭代器；这里只读取 Redis，不查询数据库。
        _redis->hgetall(key, std::inserter(fields, fields.end()));
        if (fields.empty()) {
            return std::nullopt;
        }

        //3.逐字段反序列化，损坏的 JSON 按缓存格式错误处理
        Json::Value userJson(Json::objectValue);
        for (const auto& field : fields) {
            std::string error;
            if (!bitejson::unserialize(field.second, &userJson[field.first], &error)) {
                ERR("用户缓存字段不是有效 JSON: key={}", key);
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
            }
        }

        //4.校验字段类型和状态，避免 JSON 默认转换掩盖损坏的数据
        if (userJson.size() != 5 || !userJson["userId"].isString() || !userJson["nickname"].isString()
            || !userJson["email"].isString() || !userJson["password"].isString() || !userJson["status"].isInt()
            || (userJson["status"].asInt() != static_cast<int>(UserStatus::OFFLINE)
                && userJson["status"].asInt() != static_cast<int>(UserStatus::ONLINE))) {
            ERR("用户缓存字段不完整或类型错误: key={}", key);
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
        }

        //5.逐字段构造用户信息
        UserInfo userInfo;
        userInfo._userId = userJson["userId"].asString();
        userInfo._nickname = userJson["nickname"].asString();
        userInfo._email = userJson["email"].asString();
        userInfo._password = userJson["password"].asString();
        userInfo._status = static_cast<UserStatus>(userJson["status"].asInt());

        //6.校验必填值及当前索引，拒绝放在其他用户键下的完整记录
        if (userInfo._userId.empty() || userInfo._nickname.empty() || userInfo._email.empty()
            || userInfo._password.empty() || userInfo._email != email) {
            ERR("用户缓存与查询索引不一致: key={}", key);
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_FORMAT_ERROR);
        }
        return userInfo;
    } catch (const sw::redis::Error& error) {
        ERR("读取用户缓存失败: key={}, error={}", key, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_REDIS_ERROR);
    }
}

void UserData::deleteUserCache(const UserInfo& userInfo) {
    //1.确认能够定位用户的三个缓存入口
    if (userInfo._userId.empty() || userInfo._nickname.empty() || userInfo._email.empty()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }
    try {
        //2.同一条 DEL 删除三个索引，避免只删 ID 缓存而仍从昵称或邮箱读到旧状态
        const std::vector<std::string> keys{
            "user:" + userInfo._userId, "user:nickname:" + userInfo._nickname, "user:email:" + userInfo._email};
        // 返回删除数量为 0 表示缓存本来就不存在，可视作清理完成；命令失败会抛出 Redis 异常。
        _redis->del(keys.begin(), keys.end());
    } catch (const sw::redis::Error&) {
        ERR("{}", "删除用户缓存失败");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_REDIS_ERROR);
    }
}

}  // namespace userService
