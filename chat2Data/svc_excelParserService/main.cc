#include <chrono>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <thread>

#include <bite_scaffold/log.h>
#include <gflags/gflags.h>

#include "excelParserServer.h"

DEFINE_int32(excel_port, 9003, "Excel 解析 RPC 监听端口");
DEFINE_string(excel_service, "ExcelParserService", "Excel 解析子服务注册名称");
DEFINE_string(excel_addr, "172.18.0.2:9003", "向文件子服务公布的 host:port 地址");
DEFINE_string(registry_addr, "http://dev-etcd:2379", "Etcd 服务注册地址");
DEFINE_string(excel_temp_dir, "", "本机临时文件根目录，空时使用系统临时目录；无需共享挂载");

DEFINE_bool(log_async, false, "是否使用异步日志");
DEFINE_int32(log_level, 2, "日志级别：0 trace，1 debug，2 info，3 warn，4 error，5 critical，6 off");
DEFINE_string(log_format, "[%H:%M:%S][%-7l]: %v", "bitelog 日志格式");
DEFINE_string(log_path, "stdout", "日志输出位置，stdout 表示控制台");

namespace {

static volatile std::sig_atomic_t exitSignal = 0;
static constexpr auto EXIT_POLL_INTERVAL = std::chrono::milliseconds(100);

void handleExitSignal(int signalNumber) {
    // 信号上下文只记录退出请求，资源回收及日志交给主线程。
    exitSignal = signalNumber;
}

}  // namespace

int main(int argc, char* argv[]) {
    try {
        //1.解析参数并初始化项目日志，日志尚不可用时只向 stderr 报告
        gflags::SetUsageMessage("chat2Data 内部 Excel 解析 RPC 服务");
#if defined(__SANITIZE_ADDRESS__)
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
        std::cerr << "Excel 解析服务日志初始化失败: " << error.what() << '\n';
        return EXIT_FAILURE;
    }

    try {
        //2.先登记退出信号，监听期间仅由主线程管理服务器生命周期
        if (std::signal(SIGINT, handleExitSignal) == SIG_ERR
            || std::signal(SIGTERM, handleExitSignal) == SIG_ERR) {
            throw std::runtime_error("注册 Excel 解析服务退出信号处理函数失败");
        }
        excelParserService::RegisterCenterConfig config;
        config._etcdAddr = FLAGS_registry_addr;
        config._serviceName = FLAGS_excel_service;
        config._serviceAddr = FLAGS_excel_addr;

        //3.构建器创建解析调用链、启动 RPC 并向注册中心公布服务
        excelParserService::ExcelParserServerBuilder builder;
        auto server = builder.setPort(FLAGS_excel_port).setRegisterCenterConfig(config)
            .setTempDirectory(FLAGS_excel_temp_dir).build();
        server->start();

        //4.主线程等待信号或监听终止，离开作用域时停止并等待在途解析请求结束
        while (exitSignal == 0 && server->isRunning()) {
            std::this_thread::sleep_for(EXIT_POLL_INTERVAL);
        }
        if (exitSignal != 0) {
            INF("收到退出信号: {}，开始退出 Excel 解析服务", static_cast<int>(exitSignal));
            return EXIT_SUCCESS;
        }
        ERR("{}", "Excel 解析 RPC 监听意外结束");
        return EXIT_FAILURE;
    } catch (const std::exception& error) {
        ERR("Excel 解析服务启动或运行失败: {}", error.what());
        return EXIT_FAILURE;
    }
}
