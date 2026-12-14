#include <bite_scaffold/log.h>
#include <gtest/gtest.h>
#include <gflags/gflags.h>

#include "testSupport.h"

namespace databaseService {
namespace test {

void expectError(const std::function<void()>& operation, chat2Data::ErrorCode code) {
    try {
        //1.执行操作，正常返回意味着没有抛出预期异常，必须显式记录失败
        operation();
        ADD_FAILURE() << "Expected Chat2DataException: " << static_cast<int>(code);
    } catch (const chat2Data::Chat2DataException& error) {

        //2.捕获项目异常后核对具体错误码，避免只验证“发生了某种失败”。
        EXPECT_EQ(error.getErrorCode(), code);
    }
}

}  // namespace test
}  // namespace databaseService

/**
 * @brief 数据库模块测试的共同入口，初始化日志和 gtest，并将跳过状态传递给 CTest。
 * @param argc 命令行参数数量，由 gtest 读取筛选等测试选项。
 * @param argv 命令行参数数组。
 * @return 全部通过返回 0，测试失败返回 gtest 失败状态，无失败但存在跳过用例时返回 77。
 */
int main(int argc, char** argv) {
    //1.先初始化业务代码使用的日志，再初始化 gtest，避免测试调用驱动时日志环境尚未准备
    constexpr int SKIPPED_TEST_EXIT_CODE = 77;
#if defined(__SANITIZE_ADDRESS__)
    // brpc 协程切换的用户栈不能直接用于当前 ASan；沿用正式服务入口的 pthread 用户回调方式。
    gflags::SetCommandLineOptionWithMode("usercode_in_pthread", "true", gflags::SET_FLAGS_DEFAULT);
#endif
    bitelog::log_settings settings;
    settings.level = 5;
    bitelog::bitelog_init(settings);
    testing::InitGoogleTest(&argc, argv);

    //2.执行测试，真实失败优先向外报告，不能被后续的跳过判断覆盖。
    const int status = RUN_ALL_TESTS();
    if (status != 0) {
        return status;
    }

    //3.后端配置缺失等情况导致用例跳过时返回约定值 77，CTest 据此显示跳过，不计作完整验证通过。
    return testing::UnitTest::GetInstance()->skipped_test_count() == 0 ? 0 : SKIPPED_TEST_EXIT_CODE;
}
