#include <chrono>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <thread>

#include <bite_scaffold/log.h>
#include <gflags/gflags.h>

#include "gatewayServer.h"

DEFINE_string(gateway_host, "0.0.0.0", "网关 HTTP 监听地址");
DEFINE_int32(gateway_port, 9000, "网关 HTTP 监听端口，0 表示系统分配");
DEFINE_string(etcd_addr, "http://dev-etcd:2379", "Etcd 服务发现地址");
DEFINE_string(user_service, "userService", "用户子服务名称");
DEFINE_string(file_service, "FileService", "文件子服务名称");
DEFINE_string(db_service, "DataBaseService", "数据库子服务名称");
DEFINE_string(ai_service, "AiService", "AI 子服务名称");
DEFINE_bool(log_async, false, "是否使用异步日志");
DEFINE_int32(log_level, 1, "日志级别：0 trace，1 debug，2 info，3 warn，4 error，5 critical，6 off");
DEFINE_string(log_format, "[%H:%M:%S][%-7l]: %v", "bitelog 日志格式");
DEFINE_string(log_path, "stdout", "日志输出路径，stdout 表示控制台");

namespace {

// sig_atomic_t 允许信号处理函数安全赋值；这里只记录信号，不执行日志、互斥锁或 HTTP 停止操作。
static volatile std::sig_atomic_t exitSignal = 0;
static constexpr auto EXIT_POLL_INTERVAL = std::chrono::milliseconds(100);

void handleExitSignal(int signalNumber) {
    // 异步信号上下文只写 sig_atomic_t；日志、加锁和线程回收留给主循环执行。
    exitSignal = signalNumber;
}

}  // namespace

int main(int argc, char* argv[]) {
    try {
        //1.解析运行参数并检查日志级别，日志初始化完成后再构建组件
        gflags::SetUsageMessage("chat2Data 网关服务");
        // 第三个参数 true 表示从 argc/argv 移除已识别的 gflags 参数。
        gflags::ParseCommandLineFlags(&argc, &argv, true);
        if (FLAGS_log_level < static_cast<int>(spdlog::level::trace) ||
            FLAGS_log_level > static_cast<int>(spdlog::level::off)) {
            throw std::invalid_argument("log_level 必须在 0~6 范围内");
        }
        //2.初始化日志，后续构建器与组件的日志宏依赖此对象已经可用
        bitelog::log_settings settings;
        settings.async = FLAGS_log_async;
        settings.level = FLAGS_log_level;
        settings.format = FLAGS_log_format;
        settings.path = FLAGS_log_path;
        bitelog::bitelog_init(settings);
    } catch (const std::exception& error) {
        std::cerr << "网关日志初始化失败: " << error.what() << '\n';
        return EXIT_FAILURE;
    }

    try {
        INF("{}", "开始启动 chat2Data 网关");

        //3.登记退出信号，再构建包含服务发现和 HTTP 监听的服务器
        if (std::signal(SIGINT, handleExitSignal) == SIG_ERR ||
            std::signal(SIGTERM, handleExitSignal) == SIG_ERR) {
            throw std::runtime_error("注册网关退出信号处理函数失败");
        }
        GatewayService::GatewayServerBuilder builder;
        auto gateway = builder.setHttpServer(FLAGS_gateway_host, FLAGS_gateway_port)
            .setServiceDiscovery(FLAGS_etcd_addr,
                {FLAGS_user_service, FLAGS_file_service, FLAGS_db_service, FLAGS_ai_service},
                FLAGS_user_service, FLAGS_file_service, FLAGS_db_service, FLAGS_ai_service)
            .build();
        // build 按约定返回已启动的服务器；start 支持幂等调用，可安全复用启动入口。
        if (!gateway->start()) {
            throw std::runtime_error("网关 HTTP 启动失败");
        }
        //4.等待退出信号或监听意外结束，短暂休眠避免主线程忙等占用 CPU
        while (exitSignal == 0 && gateway->isRunning()) {
            std::this_thread::sleep_for(EXIT_POLL_INTERVAL);
        }
        const bool requestedExit = exitSignal != 0;
        if (requestedExit) {
            INF("收到退出信号: {}，开始停止网关", static_cast<int>(exitSignal));
        } else {
            ERR("{}", "网关 HTTP 监听意外结束");
        }
        //5.控制线程按顺序停止 HTTP 与服务发现；只有外部正常请求退出才返回成功退出码
        gateway->stop();
        INF("{}", "chat2Data 网关主程序退出");
        return requestedExit ? EXIT_SUCCESS : EXIT_FAILURE;
    } catch (const std::exception& error) {
        ERR("网关启动或运行失败: {}", error.what());
        return EXIT_FAILURE;
    }
}
