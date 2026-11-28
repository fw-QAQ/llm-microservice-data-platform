#include "chat2ExcelServer.h"
#include <bite_scaffold/log.h>
#include <gflags/gflags.h>

#include <chrono>
#include <csignal>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

DEFINE_string(host, "0.0.0.0", "HTTP server listen address.");
DEFINE_int32(port, 9000, "HTTP server listen port, in 1..65535.");
DEFINE_string(deepseek_endpoint, "https://api.deepseek.com", "DeepSeek API base URL.");
DEFINE_double(temperature, 0.7, "DeepSeek sampling temperature, in 0..2.");
DEFINE_int32(max_tokens, 2048, "Maximum number of generated tokens, greater than zero.");

namespace {
volatile std::sig_atomic_t stopRequested = 0;

// 信号上下文只记录退出意图；实际停服由主线程完成。
void handleStopSignal(int) noexcept { stopRequested = 1; }

// 参数校验注册给 gflags，在构造服务器前拒绝无效配置。
bool validateHost(const char*, const std::string& value) { return !value.empty(); }
bool validatePort(const char*, gflags::int32 value) { return value >= 1 && value <= 65535; }
DEFINE_validator(host, validateHost);
DEFINE_validator(port, validatePort);
bool validateTemperature(const char*, double value) {
    return std::isfinite(value) && value >= 0 && value <= 2;
}
bool validateMaxTokens(const char*, gflags::int32 value) { return value > 0; }
DEFINE_validator(deepseek_endpoint, validateHost);
DEFINE_validator(temperature, validateTemperature);
DEFINE_validator(max_tokens, validateMaxTokens);
} // namespace

/** @brief 配置 INFO 日志，通过 gflags 读取服务/模型参数并等待停服。
 * @param argc/argv 命令行参数；默认 --host=0.0.0.0 --port=9000。
 *        支持 --deepseek_endpoint、--temperature、--max_tokens；
 *        模型密钥从 DEEPSEEK_API_KEY 环境变量读取，不放入命令行及日志。
 * @return 正常停服返回 0，启动或运行错误返回 1；帮助/参数错误由 gflags 处理。
 * @throws 无；启动及运行异常在入口记录并转换为退出码。
 */
int main(int argc, char* argv[]) {
    try {
        bitelog::log_settings logSettings;
        logSettings.level = static_cast<int>(spdlog::level::info);
        bitelog::bitelog_init(logSettings);
        gflags::SetUsageMessage("Chat2ExcelEasy: --host=0.0.0.0 --port=9000 "
            "--temperature=0.7 --max_tokens=2048 --deepseek_endpoint=https://api.deepseek.com; "
            "set DEEPSEEK_API_KEY in the environment.");
        gflags::ParseCommandLineFlags(&argc, &argv, true);
        if (argc != 1) throw std::invalid_argument("Use named flags: --host=<address> --port=<port>");
        std::signal(SIGINT, handleStopSignal);
        std::signal(SIGTERM, handleStopSignal);
        Chat2ExcelServer::ModelConfig modelConfig;
        if (const char* key = std::getenv("DEEPSEEK_API_KEY")) modelConfig.apiKey = key;
        modelConfig.endpoint = FLAGS_deepseek_endpoint;
        modelConfig.temperature = FLAGS_temperature;
        modelConfig.maxTokens = FLAGS_max_tokens;
        Chat2ExcelServer server(FLAGS_host, FLAGS_port, "", modelConfig);
        server.startServer();
        while (!stopRequested && server.isRunning()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        const bool requested = stopRequested != 0;
        server.stopServer();
        if (!requested) {
            ERR("HTTP server stopped unexpectedly");
            return 1;
        }
        return 0;
    } catch (const std::exception& error) {
        if (bitelog::g_logger) {
            ERR("Cannot run HTTP server: {}", error.what());
        } else {
            std::cerr << error.what() << '\n';
        }
        return 1;
    }
}
