#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>

#include <bite_scaffold/log.h>
#include <gflags/gflags.h>

#include "userServerBuilder.h"

namespace brpc {
DECLARE_bool(graceful_quit_on_sigterm);
}
//MySQL的设置
// MySQL 位于独立容器，主机应使用数据库容器名，不能填用户服务自身的 RPC 注册 IP。
DEFINE_string(mysql_host, "dev-mysql", "MySQL 主机");
DEFINE_int32(mysql_port, 3306, "MySQL 端口，1~65535");
DEFINE_string(mysql_user, "root", "MySQL 用户名");
DEFINE_string(mysql_password, "123456", "MySQL 密码，可使用 --fromenv=mysql_password 读取环境变量");
DEFINE_string(mysql_database, "chat2Data", "MySQL 数据库名");
DEFINE_string(mysql_charset, "utf8mb4", "MySQL 字符集");
//Redis的设置
// Redis 同样使用自己的容器名，Docker 网络会解析到缓存服务当前的地址。
DEFINE_string(redis_host, "dev-redis", "Redis 主机");
DEFINE_int32(redis_port, 6379, "Redis 端口，1~65535");
DEFINE_string(redis_password, "123456", "Redis 密码，可使用 --fromenv=redis_password 读取环境变量");
DEFINE_int32(redis_db, 0, "Redis 数据库索引，非负");

//rpc服务器的配置
DEFINE_int32(user_port, 9001, "用户 RPC 监听端口，1~65535");
DEFINE_string(user_service, "userService", "用户子服务注册名称，与网关配置一致");
DEFINE_string(user_addr, "172.18.0.6:9001", "用户子服务对外公布的 host:port 地址");

DEFINE_string(registry_addr, "http://dev-etcd:2379", "服务注册使用的 Etcd 地址");
DEFINE_string(etcd_addr, "http://dev-etcd:2379", "服务发现使用的 Etcd 地址");
DEFINE_string(db_service, "DataBaseService", "退出登录清理数据库连接的服务名");
DEFINE_string(notify_service, "NotifyService", "需要监控并调用的通知子服务名称");

DEFINE_bool(log_async, false, "是否使用异步日志");
DEFINE_int32(log_level, 2, "日志级别：0 trace，1 debug，2 info，3 warn，4 error，5 critical，6 off");
DEFINE_string(log_format, "[%H:%M:%S][%-7l]: %v", "bitelog 日志格式");
DEFINE_string(log_path, "stdout", "日志输出路径，stdout 表示控制台");

int main(int argc, char* argv[]) {
    try {
        //1.解析参数并初始化日志，初始化失败直接写 stderr，不调用依赖日志对象的宏
        gflags::SetUsageMessage("chat2Data 用户 RPC 服务");
        // 使用 brpc 自带的 SIGTERM 优雅退出开关，信号处理和请求回收交给框架。
        brpc::FLAGS_graceful_quit_on_sigterm = true;
#if defined(__SANITIZE_ADDRESS__)
        // 当前 BRPC 的 bthread 切栈异常路径与 ASan 不兼容，实际业务入口默认使用 pthread。
        // 只调整 ASan 构建的默认执行模式，保留内存检测以及显式命令行配置。
        gflags::SetCommandLineOptionWithMode("usercode_in_pthread", "true", gflags::SET_FLAGS_DEFAULT);
#endif
        gflags::ParseCommandLineFlags(&argc, &argv, true);
        if (FLAGS_log_level < static_cast<int>(spdlog::level::trace)
            || FLAGS_log_level > static_cast<int>(spdlog::level::off)) {
            throw std::invalid_argument("log_level 必须在 0~6 范围内");
        }
        bitelog::log_settings logSettings;
        logSettings.async = FLAGS_log_async;
        logSettings.level = FLAGS_log_level;
        logSettings.format = FLAGS_log_format;
        logSettings.path = FLAGS_log_path;
        bitelog::bitelog_init(logSettings);
    } catch (const std::exception& error) {
        std::cerr << "用户服务日志初始化失败: " << error.what() << '\n';
        return EXIT_FAILURE;
    }

    try {
        //2.组织连接和注册配置，参数合法性由对应工厂和构建器负责
        userService::MysqlConfig mysqlConfig;
        mysqlConfig.host = FLAGS_mysql_host;
        mysqlConfig.port = static_cast<unsigned int>(FLAGS_mysql_port);
        mysqlConfig.user = FLAGS_mysql_user;
        mysqlConfig.passwd = FLAGS_mysql_password;
        mysqlConfig.db = FLAGS_mysql_database;
        mysqlConfig.cset = FLAGS_mysql_charset;

        userService::RedisConfig redisConfig;
        redisConfig.host = FLAGS_redis_host;
        redisConfig.port = FLAGS_redis_port;
        redisConfig.passwd = FLAGS_redis_password;
        redisConfig.db = FLAGS_redis_db;
        // 两种连接池容量及 Redis ACL 用户沿用配置结构体的默认值。

        // 工厂启用内置调试服务；复制认证信息后清空 flag 当前值和运行时默认值，避免 /flags 返回密码。
        gflags::SetCommandLineOptionWithMode("mysql_password", "", gflags::SET_FLAGS_DEFAULT);
        gflags::SetCommandLineOptionWithMode("redis_password", "", gflags::SET_FLAGS_DEFAULT);
        FLAGS_mysql_password.clear();
        FLAGS_redis_password.clear();

        userService::RegisterCenterConfig registerConfig;
        registerConfig._etcdAddr = FLAGS_registry_addr;
        registerConfig._serviceName = FLAGS_user_service;
        registerConfig._serviceAddr = FLAGS_user_addr;

        //3.构建器统一创建共享连接句柄、RPC、监控和注册，保持其存活以持续续租
        userService::UserServerBuilder builder;
        auto server = builder.setMysqlConfig(mysqlConfig)
            .setRedisConfig(redisConfig)
            .setPort(FLAGS_user_port)
            .setRegisterCenterConfig(registerConfig)
            .setEtcdAddr(FLAGS_etcd_addr)
            .setWatchServices({FLAGS_notify_service, FLAGS_db_service})
            .setDatabaseServiceName(FLAGS_db_service)
            .setNotifyServiceName(FLAGS_notify_service)
            .build();

        //4.主线程直接等待 Ctrl+C，由 brpc 完成退出信号处理和 RPC 停止
        server->start();
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        ERR("用户服务启动或运行失败: {}", error.what());
        return EXIT_FAILURE;
    }
}
