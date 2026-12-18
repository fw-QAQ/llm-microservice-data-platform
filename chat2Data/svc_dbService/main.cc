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

#include "dbServer.h"
#include "dbServerBuilder.h"
// listen_port 决定本机监听哪个端口，service_addr 决定其他服务通过哪个地址访问它。
DEFINE_int32(listen_port, 9005, "数据库 RPC 监听端口");
DEFINE_string(service_name, "DataBaseService", "数据库子服务注册名称");
DEFINE_string(service_addr, "172.18.0.6:9005", "向其他服务公布的 host:port 地址");
DEFINE_string(etcd_addr, "http://dev-etcd:2379", "服务注册与发现地址");
DEFINE_string(user_service, "userService", "内部身份查询使用的用户服务名");
DEFINE_string(file_service, "FileService", "文件 ID 查询服务名");
DEFINE_string(sqlite_directory, "", "SQLite 下载根目录，空值使用 svc_dbService/build/sqlite");
// 这组 MySQL 参数只用于共享的 Excel 连接。用户自己连接 MySQL 时使用请求中的配置。
DEFINE_string(mysql_host, "dev-mysql", "MySQL 主机");
DEFINE_int32(mysql_port, 3306, "MySQL 端口");
DEFINE_string(mysql_user, "root", "MySQL 用户");
DEFINE_string(mysql_password, "", "MySQL 密码，可用 --fromenv=mysql_password 提供");
DEFINE_string(mysql_database, "chat2Data", "已经手动创建固定表的业务数据库");
// Tracker 负责定位存储文件的节点。数据库服务拿到 FastDFS ID 后，通过这组配置下载 SQLite 文件。
DEFINE_string(fdfs_trackers, "dev-tracker:22122", "FastDFS Tracker 列表，用逗号分隔");
DEFINE_int32(fdfs_connect_timeout, 3, "FastDFS 连接超时，秒");
DEFINE_int32(fdfs_network_timeout, 10, "FastDFS 网络超时，秒");
DEFINE_int32(rpc_timeout_ms, 30000, "依赖服务 RPC 超时，毫秒");
DEFINE_bool(log_async, false, "是否使用异步日志");
DEFINE_int32(log_level, 2, "日志级别，0~6");
DEFINE_string(log_format, "[%H:%M:%S][%-7l]: %v", "bitelog 日志格式");
DEFINE_string(log_path, "stdout", "日志输出位置");

namespace {

static volatile std::sig_atomic_t exitSignal = 0;

/** @brief 收到退出信号时通知主循环停止。signalNumber 是系统传入的信号编号。 */
void handleExitSignal(int signalNumber) {
    // 信号可能打断正在持锁的代码。这里只记录编号，把日志和资源回收留给主线程。
    exitSignal = signalNumber;
}

}  // namespace

int main(int argc, char* argv[]) {
    try {
        //1.使用 gflags 自带的 flagfile/fromenv 读取配置，先初始化项目日志
        gflags::SetUsageMessage("chat2Data 数据库 RPC 服务");
#if defined(__SANITIZE_ADDRESS__)
        // 地址检查工具需要跟踪线程栈。默认用系统线程执行 brpc 回调，避免协程切换栈干扰检查。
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
        std::cerr << "数据库服务日志初始化失败: " << error.what() << '\n';
        return EXIT_FAILURE;
    }

    try {
        //2.分别准备共享 Excel 数据库、SQLite 下载客户端和服务注册需要的配置
        databaseService::MySQLConfig mysql;
        mysql._host = FLAGS_mysql_host;
        mysql._port = static_cast<unsigned int>(FLAGS_mysql_port);
        mysql._user = FLAGS_mysql_user;
        mysql._password = FLAGS_mysql_password;
        mysql._database = FLAGS_mysql_database;
        bitefdfs::fdfs_settings fdfs;
        biteutil::STR::split(FLAGS_fdfs_trackers, ",", fdfs.trackers);
        fdfs.connect_timeout = FLAGS_fdfs_connect_timeout;
        fdfs.network_timeout = FLAGS_fdfs_network_timeout;
        // MySQL 配置已保存连接所需的密码，清除命令行参数中的副本，减少敏感信息残留。
        gflags::SetCommandLineOptionWithMode("mysql_password", "", gflags::SET_FLAGS_DEFAULT);
        FLAGS_mysql_password.clear();
        databaseService::RegisterCenterConfig registry;
        registry._etcdAddr = FLAGS_etcd_addr;
        registry._serviceName = FLAGS_service_name;
        registry._serviceAddr = FLAGS_service_addr;

        //3.先安装退出信号处理函数，再让构建器启动监听、订阅依赖并注册本服务
        if (std::signal(SIGINT, handleExitSignal) == SIG_ERR
            || std::signal(SIGTERM, handleExitSignal) == SIG_ERR) {
            throw std::runtime_error("数据库服务退出信号处理初始化失败");
        }
        databaseService::DBServerBuilder builder;
        std::shared_ptr<databaseService::DBServer> server = builder.setMysqlConfig(mysql)
            .setFastDFSConfig(fdfs).setPort(FLAGS_listen_port).setRegisterCenterConfig(registry)
            .setEtcdAddr(FLAGS_etcd_addr).setWatchServices({FLAGS_user_service, FLAGS_file_service})
            .setDependencyServices(FLAGS_file_service, FLAGS_user_service)
            .setBusinessConfig(FLAGS_sqlite_directory, FLAGS_rpc_timeout_ms).build();
        server->start();

        //4.主线程定期查看退出标志和监听状态，收到信号或发现服务停止时统一回收资源
        static const std::chrono::milliseconds EXIT_POLL_INTERVAL = std::chrono::milliseconds(100);
        while (exitSignal == 0 && server->isRunning()) {
            std::this_thread::sleep_for(EXIT_POLL_INTERVAL);
        }
        server->stop();
        // 收到退出信号属于正常停服。没有收到信号却停止监听，向启动进程报告异常退出。
        return exitSignal == 0 ? EXIT_FAILURE : EXIT_SUCCESS;
    } catch (const std::exception& error) {
        ERR("数据库服务启动或运行失败: reason={}", error.what());
        return EXIT_FAILURE;
    }
}
