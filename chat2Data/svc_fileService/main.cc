#include <chrono>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

#include <bite_scaffold/log.h>
#include <bite_scaffold/util.h>
#include <gflags/gflags.h>

#include "fileServer.h"
#include "fileServerBuilder.h"
//rpc服务器的端口
DEFINE_int32(listen_port, 9004, "文件 RPC 监听端口");
DEFINE_string(service_name, "FileService", "文件子服务注册名称");
DEFINE_string(service_addr, "172.18.0.2:9004", "向其他服务公布的 host:port 地址");
DEFINE_string(etcd_addr, "http://dev-etcd:2379", "服务注册与发现地址");
DEFINE_string(user_service, "userService", "内部身份查询使用的用户服务名");
DEFINE_string(db_service, "DataBaseService", "动态表与 SQLite 连接清理服务名");
DEFINE_string(excel_service, "ExcelParserService", "工作簿解析服务名");
DEFINE_string(mysql_host, "dev-mysql", "MySQL 主机");
DEFINE_int32(mysql_port, 3306, "MySQL 端口");
DEFINE_string(mysql_user, "root", "MySQL 用户");
DEFINE_string(mysql_password, "", "MySQL 密码，可用 --fromenv=mysql_password 提供");
DEFINE_string(mysql_database, "chat2Data", "已经手动创建固定表的业务数据库");
DEFINE_string(redis_host, "dev-redis", "Redis 主机");
DEFINE_int32(redis_port, 6379, "Redis 端口");
DEFINE_string(redis_user, "default", "Redis ACL 用户");
DEFINE_string(redis_password, "", "Redis 密码，可用 --fromenv=redis_password 提供");
DEFINE_int32(redis_db, 0, "Redis 数据库索引");
DEFINE_string(fdfs_trackers, "dev-tracker:22122", "FastDFS Tracker 列表，用逗号分隔");
DEFINE_int32(fdfs_connect_timeout, 3, "FastDFS 连接超时，秒");
DEFINE_int32(fdfs_network_timeout, 10, "FastDFS 网络超时，秒");
DEFINE_uint64(max_file_bytes, 10 * 1024 * 1024, "上传文件大小上限，字节");
DEFINE_int32(rpc_timeout_ms, 30000, "依赖服务 RPC 超时，毫秒");
DEFINE_bool(log_async, false, "是否使用异步日志");
DEFINE_int32(log_level, 2, "日志级别，0~6");
DEFINE_string(log_format, "[%H:%M:%S][%-7l]: %v", "bitelog 日志格式");
DEFINE_string(log_path, "stdout", "日志输出位置");

namespace {

static volatile std::sig_atomic_t exitSignal = 0;

void handleExitSignal(int signalNumber) {
    // 信号处理仅记录标志，回收和日志由主线程完成。
    exitSignal = signalNumber;
}

}  // namespace

int main(int argc, char* argv[]) {
    try {
        //1.使用 gflags 自带的 flagfile/fromenv 读取配置，先初始化项目日志
        gflags::SetUsageMessage("chat2Data 文件 RPC 服务");
#if defined(__SANITIZE_ADDRESS__)
        gflags::SetCommandLineOptionWithMode("usercode_in_pthread", "true", gflags::SET_FLAGS_DEFAULT);
#endif
        gflags::ParseCommandLineFlags(&argc, &argv, true);
        if (FLAGS_log_level < 0 || FLAGS_log_level > 6) {
            throw std::invalid_argument("log_level 必须在 0~6 范围内");
        }
        bitelog::log_settings logSettings;
        logSettings.async = FLAGS_log_async;
        logSettings.level = FLAGS_log_level;
        logSettings.format = FLAGS_log_format;
        logSettings.path = FLAGS_log_path;
        bitelog::bitelog_init(logSettings);
    } catch (const std::exception& error) {
        std::cerr << "文件服务日志初始化失败: " << error.what() << '\n';
        return EXIT_FAILURE;
    }

    try {
        //2.只组织配置，连接参数和运行限制分别由既有工厂和业务对象检查
        biteodb::mysql_settings mysql;
        mysql.host = FLAGS_mysql_host;
        mysql.port = static_cast<unsigned int>(FLAGS_mysql_port);
        mysql.user = FLAGS_mysql_user;
        mysql.passwd = FLAGS_mysql_password;
        mysql.db = FLAGS_mysql_database;
        biteredis::redis_settings redis;
        redis.host = FLAGS_redis_host;
        redis.port = FLAGS_redis_port;
        redis.user = FLAGS_redis_user;
        redis.passwd = FLAGS_redis_password;
        redis.db = FLAGS_redis_db;
        bitefdfs::fdfs_settings fdfs;
        biteutil::STR::split(FLAGS_fdfs_trackers, ",", fdfs.trackers);
        fdfs.connect_timeout = FLAGS_fdfs_connect_timeout;
        fdfs.network_timeout = FLAGS_fdfs_network_timeout;
        gflags::SetCommandLineOptionWithMode("mysql_password", "", gflags::SET_FLAGS_DEFAULT);
        gflags::SetCommandLineOptionWithMode("redis_password", "", gflags::SET_FLAGS_DEFAULT);
        FLAGS_mysql_password.clear();
        FLAGS_redis_password.clear();
        fileService::RegisterCenterConfig registry;
        registry._etcdAddr = FLAGS_etcd_addr;
        registry._serviceName = FLAGS_service_name;
        registry._serviceAddr = FLAGS_service_addr;

        //3.构建器初始化 SDK 和连接、启动 RPC、初始化发现并注册
        if (std::signal(SIGINT, handleExitSignal) == SIG_ERR
            || std::signal(SIGTERM, handleExitSignal) == SIG_ERR) {
            throw std::runtime_error("文件服务退出信号处理初始化失败");
        }
        fileService::FileServerBuilder builder;
        auto server = builder.setMysqlConfig(mysql).setRedisConfig(redis).setFastDFSConfig(fdfs)
            .setPort(FLAGS_listen_port).setRegisterCenterConfig(registry).setEtcdAddr(FLAGS_etcd_addr)
            .setWatchServices({FLAGS_user_service, FLAGS_excel_service, FLAGS_db_service, "AiService"})
            .setDatabaseServiceName(FLAGS_db_service)
            .setDependencyServices(FLAGS_user_service, FLAGS_excel_service)
            .setBusinessLimits(FLAGS_max_file_bytes, FLAGS_rpc_timeout_ms).build();
        server->start();

        //4.等待退出请求，作用域退出时先等待 RPC，再释放各项依赖
        static constexpr auto EXIT_POLL_INTERVAL = std::chrono::milliseconds(100);
        while (exitSignal == 0 && server->isRunning()) {
            std::this_thread::sleep_for(EXIT_POLL_INTERVAL);
        }
        return exitSignal == 0 ? EXIT_FAILURE : EXIT_SUCCESS;
    } catch (const std::exception& error) {
        ERR("文件服务启动或运行失败: reason={}", error.what());
        return EXIT_FAILURE;
    }
}
