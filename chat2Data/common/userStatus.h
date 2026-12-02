#pragma once

namespace chat2Data {

// 用户在线状态；枚举值同时用于数据库和缓存中的数值存储。
enum class UserStatus {
    OFFLINE = 0,  // 离线。
    ONLINE = 1    // 在线。
};

}  // namespace chat2Data
