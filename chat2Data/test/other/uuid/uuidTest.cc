#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <future>
#include <limits>
#include <regex>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>

#include <sys/resource.h>

#include <gtest/gtest.h>

#include "utils.h"

namespace chat2Data {
namespace {

static constexpr std::size_t UUID_LENGTH = 18;  // 16 个十六进制字符加两个下划线。
static constexpr std::size_t SEQUENCE_OFFSET = 14;  // 最后四位序号在格式化字符串中的起始下标。
static constexpr unsigned int HEX_RADIX = 16;
static constexpr unsigned int SEQUENCE_MODULUS = std::numeric_limits<std::uint16_t>::max() + 1U;

/**
 * @brief 解析 UUID 末尾的四位十六进制序号，供用例比较序号数值。
 * @param value 调用方已经检查过长度的 UUID 字符串。
 * @return 末组对应的无符号整数。
 */
unsigned int readSequence(const std::string& value) {
    return static_cast<unsigned int>(std::stoul(value.substr(SEQUENCE_OFFSET), nullptr, HEX_RADIX));
}

class UtilsUuidDeathTest : public ::testing::Test {
protected:
    void SetUp() override {
        _previousDeathTestStyle = ::testing::GTEST_FLAG(death_test_style);
        // 重新执行测试子进程，保证不继承其他用例已消耗的原子计数值。
        ::testing::GTEST_FLAG(death_test_style) = "threadsafe";
    }

    void TearDown() override {
        ::testing::GTEST_FLAG(death_test_style) = _previousDeathTestStyle;
    }

    std::string _previousDeathTestStyle;  // 保存原来的子进程启动方式，在测试后恢复。
};

// 在重新执行的独立进程中检查首个序号，避免用例顺序影响函数内的静态计数器。
TEST_F(UtilsUuidDeathTest, FirstSequenceStartsAtZeroInFreshProcess) {
    EXPECT_EXIT(
        {
            const auto value = Utils::uuid();
            const bool valid = value.size() == UUID_LENGTH && value.substr(SEQUENCE_OFFSET) == "0000";
            std::_Exit(valid ? EXIT_SUCCESS : EXIT_FAILURE);
        },
        ::testing::ExitedWithCode(EXIT_SUCCESS), "");
}

// 只在测试子进程中制造随机设备无法打开的情况，验证错误传播及首次初始化失败后的重试。
TEST_F(UtilsUuidDeathTest, EntropySourceFailurePropagatesAndInitializationCanRetry) {
    EXPECT_EXIT(
        {
            struct rlimit originalLimit {};
            if (getrlimit(RLIMIT_NOFILE, &originalLimit) != 0) {
                std::_Exit(EXIT_FAILURE);
            }
            // 降低软限制使新文件无法打开，模拟 /dev/urandom 不可访问；父进程不受影响。
            auto deniedLimit = originalLimit;
            deniedLimit.rlim_cur = 0;
            if (setrlimit(RLIMIT_NOFILE, &deniedLimit) != 0) {
                std::_Exit(EXIT_FAILURE);
            }

            bool entropyFailed = false;
            try {
                Utils::uuid();
            } catch (const std::runtime_error&) {
                entropyFailed = true;
            } catch (...) {
                std::_Exit(EXIT_FAILURE);
            }
            // 恢复限制后再次调用；失败的 thread_local 初始化应允许重试且没有消耗序号。
            if (setrlimit(RLIMIT_NOFILE, &originalLimit) != 0 || !entropyFailed) {
                std::_Exit(EXIT_FAILURE);
            }

            const auto recovered = Utils::uuid();
            const bool valid = recovered.size() == UUID_LENGTH && recovered.substr(SEQUENCE_OFFSET) == "0000";
            std::_Exit(valid ? EXIT_SUCCESS : EXIT_FAILURE);
        },
        ::testing::ExitedWithCode(EXIT_SUCCESS), "");
}

// 检查宽度、下划线和小写字符，同时确认样本的随机前缀存在变化。
TEST(UtilsUuidTest, UsesFixedWidthLowercaseHexadecimalGroups) {
    const std::regex format("[0-9a-f]{4}_[0-9a-f]{8}_[0-9a-f]{4}");
    std::unordered_set<std::string> randomPrefixes;
    constexpr int SAMPLE_COUNT = 256;
    for (int index = 0; index < SAMPLE_COUNT; ++index) {
        const auto value = Utils::uuid();
        ASSERT_EQ(value.size(), UUID_LENGTH);
        EXPECT_TRUE(std::regex_match(value, format)) << value;
        randomPrefixes.insert(value.substr(0, SEQUENCE_OFFSET - 1));
    }
    EXPECT_GT(randomPrefixes.size(), 1U);
}

// 以当前序号为基准验证完整的 65536 次分配，覆盖 ffff 到 0000 的回绕而不依赖用例顺序。
TEST(UtilsUuidTest, SequenceIncrementsAndWrapsAfterSixteenBits) {
    const auto first = Utils::uuid();
    ASSERT_EQ(first.size(), UUID_LENGTH);
    const auto baseline = readSequence(first);
    for (unsigned int offset = 1; offset <= SEQUENCE_MODULUS; ++offset) {
        const auto value = Utils::uuid();
        ASSERT_EQ(value.size(), UUID_LENGTH);
        ASSERT_EQ(readSequence(value), (baseline + offset) % SEQUENCE_MODULUS) << "offset=" << offset;
    }
}

// 并发批次少于一个计数周期，可要求其序号不重复；比较集合而不假设线程完成顺序。
TEST(UtilsUuidTest, ConcurrentCallsAllocateDistinctConsecutiveSequenceNumbers) {
    constexpr std::size_t WORKER_COUNT = 8;
    constexpr std::size_t IDS_PER_WORKER = 1024;
    constexpr std::size_t TOTAL_COUNT = WORKER_COUNT * IDS_PER_WORKER;
    const auto first = Utils::uuid();
    ASSERT_EQ(first.size(), UUID_LENGTH);
    const auto baseline = readSequence(first);

    std::vector<std::future<std::vector<std::string>>> workers;
    workers.reserve(WORKER_COUNT);
    for (std::size_t worker = 0; worker < WORKER_COUNT; ++worker) {
        workers.emplace_back(std::async(std::launch::async, [=] {
            std::vector<std::string> values;
            values.reserve(IDS_PER_WORKER);
            for (std::size_t index = 0; index < IDS_PER_WORKER; ++index) {
                values.push_back(Utils::uuid());
            }
            return values;
        }));
    }

    const std::regex format("[0-9a-f]{4}_[0-9a-f]{8}_[0-9a-f]{4}");
    std::unordered_set<unsigned int> sequences;
    // future.get 等待各工作线程完成，并将线程中的异常传播回测试线程。
    for (auto& worker : workers) {
        const auto values = worker.get();
        ASSERT_EQ(values.size(), IDS_PER_WORKER);
        for (const auto& value : values) {
            ASSERT_EQ(value.size(), UUID_LENGTH);
            EXPECT_TRUE(std::regex_match(value, format)) << value;
            EXPECT_TRUE(sequences.insert(readSequence(value)).second) << value;
        }
    }
    ASSERT_EQ(sequences.size(), TOTAL_COUNT);
    // 逐个检查本批次应分配的序号，确认并发递增没有跳过或覆盖任何一次更新。
    for (std::size_t offset = 1; offset <= TOTAL_COUNT; ++offset) {
        EXPECT_EQ(sequences.count((baseline + offset) % SEQUENCE_MODULUS), 1U) << "offset=" << offset;
    }
}

}  // namespace
}  // namespace chat2Data
