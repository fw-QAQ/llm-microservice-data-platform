#include <chrono>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <thread>

#include <bite_scaffold/log.h>
#include <gflags/gflags.h>

#include "notifyServer.h"

DEFINE_string(mail_username, "19973597644@163.com", "SMTP 用户名");
DEFINE_string(mail_password, "", "SMTP 授权码，可通过 --fromenv=mail_password 读取 FLAGS_mail_password");
DEFINE_string(mail_url, "smtps://smtp.163.com:465", "SMTP 服务器地址");
DEFINE_string(mail_from, "19973597644@163.com", "发件人邮箱");
DEFINE_int32(mail_queue_capacity, 1024, "等待发送的邮件任务容量，必须大于零");

DEFINE_int32(notify_port, 9002, "通知 RPC 监听端口");
DEFINE_string(notify_service, "NotifyService", "通知子服务注册名称，调用方须使用相同名称");
DEFINE_string(notify_addr, "172.18.0.2:9002", "向内部调用方公布的 host:port 地址");
DEFINE_string(registry_addr, "http://dev-etcd:2379", "Etcd 服务注册地址");

DEFINE_bool(log_async, false, "是否使用异步日志");
DEFINE_int32(log_level, 2, "日志级别：0 trace，1 debug，2 info，3 warn，4 error，5 critical，6 off");
DEFINE_string(log_format, "[%H:%M:%S][%-7l]: %v", "bitelog 日志格式");
DEFINE_string(log_path, "stdout", "日志输出位置，stdout 表示控制台");

namespace {

// 信号处理函数只记录退出请求；日志、RPC 停止和邮件线程回收由主线程执行。
static volatile std::sig_atomic_t exitSignal = 0;
static constexpr auto EXIT_POLL_INTERVAL = std::chrono::milliseconds(100);

void handleExitSignal(int signalNumber) {
    exitSignal = signalNumber;
}

}  // namespace

int main(int argc, char* argv[]) {
    try {
        //1.解析参数并初始化项目日志，日志尚未可用时只向 stderr 报告
        gflags::SetUsageMessage("chat2Data 内部通知 RPC 服务");
#if defined(__SANITIZE_ADDRESS__)
        // 与用户服务保持一致，让 ASan 在 pthread 栈上检查 RPC 业务及异常处理。
        gflags::SetCommandLineOptionWithMode("usercode_in_pthread", "true", gflags::SET_FLAGS_DEFAULT);
#endif
        gflags::ParseCommandLineFlags(&argc, &argv, true);
        if (FLAGS_log_level < static_cast<int>(spdlog::level::trace)
            || FLAGS_log_level > static_cast<int>(spdlog::level::off)) {
            throw std::invalid_argument("log_level 必须在 0~6 范围内");
        }
        bitelog::log_settings settings;
        settings.async = FLAGS_log_async;
        settings.level = FLAGS_log_level;
        settings.format = FLAGS_log_format;
        settings.path = FLAGS_log_path;
        bitelog::bitelog_init(settings);
    } catch (const std::exception& error) {
        std::cerr << "通知服务日志初始化失败: " << error.what() << '\n';
        return EXIT_FAILURE;
    }

    try {
        //2.参考网关登记退出信号，构建及运行期间的退出请求统一留给主线程处理
        if (std::signal(SIGINT, handleExitSignal) == SIG_ERR
            || std::signal(SIGTERM, handleExitSignal) == SIG_ERR) {
            throw std::runtime_error("注册通知服务退出信号处理函数失败");
        }

        //3.整理邮箱与服务注册配置，授权码不固化在源码，也不保留在运行时 flags 中
        notifyService::mail_settings mailSettings;
        mailSettings._username = FLAGS_mail_username;
        mailSettings._password = FLAGS_mail_password;
        mailSettings._url = FLAGS_mail_url;
        mailSettings._from = FLAGS_mail_from;
        gflags::SetCommandLineOptionWithMode("mail_password", "", gflags::SET_FLAGS_DEFAULT);
        FLAGS_mail_password.clear();

        notifyService::RegisterCenterConfig registerConfig;
        registerConfig._etcdAddr = FLAGS_registry_addr;
        registerConfig._serviceName = FLAGS_notify_service;
        registerConfig._serviceAddr = FLAGS_notify_addr;

        //4.构建器先初始化全局 CURL，再启动工作线程、RPC 和注册续租
        // 非正容量转为 0，合法性检查统一由 EmailWorker 完成，避免负数转换成巨大的无符号容量。
        const std::size_t capacity = FLAGS_mail_queue_capacity > 0
            ? static_cast<std::size_t>(FLAGS_mail_queue_capacity) : 0;
        notifyService::NotifyServerBuilder builder;
        auto server = builder.setPort(FLAGS_notify_port)
            .setRegisterCenterConfig(registerConfig)
            .setMailConfig(mailSettings)
            .setQueueCapacity(capacity)
            .build();

        server->start();

        //5.等待退出信号或 RPC 监听结束，短暂休眠避免主线程忙等
        while (exitSignal == 0 && server->isRunning()) {
            std::this_thread::sleep_for(EXIT_POLL_INTERVAL);
        }
        const bool requestedExit = exitSignal != 0;
        if (requestedExit) {
            INF("收到退出信号: {}，开始退出通知服务", static_cast<int>(exitSignal));
        } else {
            ERR("{}", "通知 RPC 监听意外结束");
        }

        //6.退出作用域后由服务器析构结束 RPC，再由业务析构排空邮件并回收线程
        return requestedExit ? EXIT_SUCCESS : EXIT_FAILURE;
    } catch (const std::exception& error) {
        ERR("通知服务启动或运行失败: {}", error.what());
        return EXIT_FAILURE;
    }
}
