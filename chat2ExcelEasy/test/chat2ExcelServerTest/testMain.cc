#include <bite_scaffold/log.h>
#include <gflags/gflags.h>
#include <gtest/gtest.h>

#include <exception>
#include <iostream>
#include <string>

DEFINE_string(host, "127.0.0.1", "Address used by the HTTP server tests.");
DEFINE_int32(port, 0, "Test listen port; 0 selects an available port for each test.");

namespace {
// 测试入口允许端口 0 表示动态选择，实际监听前由测试辅助函数解析。
bool validateHost(const char*, const std::string& value) { return !value.empty(); }
bool validatePort(const char*, gflags::int32 value) { return value >= 0 && value <= 65535; }
DEFINE_validator(host, validateHost);
DEFINE_validator(port, validatePort);
} // namespace

/**
 * @brief GoogleTest 测试主函数，统一初始化参数及 INFO 日志。
 * @param argc/argv 支持 --gtest_filter/--gtest_repeat 等 GoogleTest 参数，
 *        以及 --host（默认 127.0.0.1）和 --port（默认 0，自动选端口）。
 * @return GoogleTest 测试结果，入口初始化失败返回 1；gflags 自行处理帮助及参数错误。
 * @throws 无；入口异常记录后转换为失败退出码。
 */
int main(int argc, char* argv[]) {
    try {
        // GoogleTest 先移除自己的参数，避免被 gflags 误判为未知选项。
        ::testing::InitGoogleTest(&argc, argv);
        gflags::SetUsageMessage("HTTP server tests: --host=127.0.0.1 --port=0 --gtest_filter=<pattern>");
        gflags::ParseCommandLineFlags(&argc, &argv, true);
        if (argc != 1) {
            std::cerr << "Unexpected positional arguments; use --host and --port.\n";
            return 1;
        }
        bitelog::log_settings logSettings;
        logSettings.level = static_cast<int>(spdlog::level::info);
        bitelog::bitelog_init(logSettings);
        const int result = RUN_ALL_TESTS();
        gflags::ShutDownCommandLineFlags();
        return result;
    } catch (const std::exception& error) {
        std::cerr << "Cannot initialize server tests: " << error.what() << '\n';
        return 1;
    }
}
