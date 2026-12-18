#pragma once

#include <cstdint>
#include <string>

// 配置类型在此仅声明，完整定义由使用配置对象的构建器包含，避免实体映射引入连接依赖。
namespace biteodb { struct mysql_settings; }
namespace biteredis { struct redis_settings; }

namespace chat2Data {

// 用户服务在线状态，实体与业务数据共用；数值同时用于数据库和缓存。
enum class UserStatus {
    OFFLINE = 0,  // 离线。
    ONLINE = 1    // 在线。
};

}  // namespace chat2Data

namespace userService {

// 用户信息与持久化实体共用同一个状态类型。
using chat2Data::UserStatus;

// MySQL 连接配置，直接复用脚手架工厂的参数类型。
using MysqlConfig = biteodb::mysql_settings;

// Redis 连接配置，直接复用脚手架工厂的参数类型。
using RedisConfig = biteredis::redis_settings;

struct UserInfo {
    std::string _userId;  // 业务用户 ID，不包含数据库内部自增主键。
    std::string _nickname;  // 用户昵称。
    std::string _email;  // 用户邮箱。
    std::string _password;  // 业务层处理后的密码结果；注册使用 bcrypt，供内部持久化/缓存与校验。
    UserStatus _status = UserStatus::OFFLINE;  // 账号在线状态，默认离线。
};

// 对应协议返回的用户公开信息，不携带内部密码哈希和在线状态。
struct PublicUserInfo {
    std::string _userId;  // 当前会话所属用户的业务 ID。
    std::string _nickname;  // 用户昵称。
    std::string _email;  // 用户邮箱。
};

struct SessionInfo {
    std::string _sessionId;  // 一次设备登录对应的会话 ID。
    std::string _userId;  // 会话所属用户 ID，允许多个会话属于同一用户。
};

struct VerifyCodeInfo {
    std::string _codeId;  // 验证码记录的唯一 ID。
    std::string _code;  // 六位数字验证码字符串，保留前导零，邮件发送和登录校验使用同一正文。
    std::string _email;  // 验证码绑定的邮箱。
    std::int64_t _createdAt = 0;  // 创建时间，单位为 Unix 秒。
};

}  // namespace userService
