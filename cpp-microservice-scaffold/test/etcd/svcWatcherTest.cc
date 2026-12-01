#include <atomic>
#include <chrono>
#include <cstdlib>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <unistd.h>

#include <etcd/SyncClient.hpp>
#include <etcd/v3/action_constants.hpp>
#include <gtest/gtest.h>

#include "etcd.h"
#include "log.h"

namespace {

static std::once_flag loggerInitialized;
static std::atomic<unsigned int> keySequence{0};

/** @brief 独占调用线程，按 stop 后 join 的次序清理，避免失败断言遗留线程。 */
class WatchSession {
public:
    explicit WatchSession(std::unique_ptr<bitesvc::SvcWatcher> watcher) : _watcher(std::move(watcher)) {
        std::promise<bool> result;
        _result = result.get_future();
        _worker = std::thread([this, promise = std::move(result)]() mutable {
            try {
                promise.set_value(_watcher->watch());
            } catch (...) {
                promise.set_exception(std::current_exception());
            }
        });
    }
    ~WatchSession() {
        stopAndJoin();
    }
    bool started() {
        if (_result.wait_for(std::chrono::seconds(4)) != std::future_status::ready) {
            throw std::runtime_error("服务发现初始化未在预期时间内结束");
        }
        return _result.get();
    }
    void stopAndJoin() {
        _watcher->stop();
        if (_worker.joinable()) {
            _worker.join();
        }
    }
    bitesvc::SvcWatcher& watcher() { return *_watcher; }

private:
    std::unique_ptr<bitesvc::SvcWatcher> _watcher;  // 当前用例的服务发现对象。
    std::future<bool> _result;  // watch 初始化的返回结果或异常。
    std::thread _worker;  // 由当前辅助对象负责停止和回收的初始化线程。
};

/** @brief 确保测试提前返回时释放被阻塞的回调，避免清理阶段等待自身设置的门闩。 */
class ReleaseGate {
public:
    explicit ReleaseGate(std::promise<void>& promise) : _promise(promise) {}
    ~ReleaseGate() { release(); }
    void release() {
        if (!_released) {
            _promise.set_value();
            _released = true;
        }
    }

private:
    std::promise<void>& _promise;  // 唤醒受控回调的 promise。
    bool _released = false;  // 保证只设置一次完成状态。
};

class SvcWatcherStopTest : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        std::call_once(loggerInitialized, [] {
            bitelog::log_settings settings;
            settings.level = static_cast<int>(spdlog::level::err);
            bitelog::bitelog_init(settings);
        });
    }
    std::unique_ptr<bitesvc::SvcWatcher> makeWatcher(const std::string& address,
        bitesvc::SvcWatcher::ModCallbck online = {}, bitesvc::SvcWatcher::ModCallbck offline = {}) {
        return std::make_unique<bitesvc::SvcWatcher>(address, std::move(online), std::move(offline));
    }
};

class SvcWatcherLiveTest : public SvcWatcherStopTest {
protected:
    void SetUp() override {
        const char* address = std::getenv("ETCD_TEST_ENDPOINT");
        _address = address ? address : "http://dev-etcd:2379";
        _client = std::make_unique<etcd::SyncClient>(_address);
        _client->set_grpc_timeout(std::chrono::seconds(1));
        if (!_client->head().is_ok()) {
            GTEST_SKIP() << "真实 Etcd 不可用，跳过需要它的事件测试";
        }
        _service = "codexWatcherStop_" + std::to_string(::getpid()) + "_" +
            std::to_string(keySequence.fetch_add(1));
        _key = "/" + _service + "/node";
    }
    void TearDown() override {
        if (_client && !_key.empty()) {
            try {
                const auto result = _client->rm(_key);
                // 没有创建过该键的用例，删除时允许 SDK 文档约定的 KEY_NOT_FOUND。
                EXPECT_TRUE(result.is_ok() || result.error_code() == etcdv3::ERROR_KEY_NOT_FOUND)
                    << result.error_message();
            } catch (const std::exception& error) {
                ADD_FAILURE() << "清理本用例注册键失败: " << error.what();
            }
        }
    }
    void put(const std::string& value = "127.0.0.1:57321") {
        const auto result = _client->put(_key, value);
        ASSERT_TRUE(result.is_ok()) << result.error_message();
    }
    bool waitFor(const std::atomic<int>& counter, int value) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (counter.load() < value && std::chrono::steady_clock::now() < end) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return counter.load() >= value;
    }

    std::string _address;  // 当前测试 Etcd 地址，可由环境变量覆盖。
    std::unique_ptr<etcd::SyncClient> _client;  // 同步写入和清理测试键，隔离控制侧异步任务的生命周期。
    std::string _service;  // 包含进程标识和计数的独立测试服务名称。
    std::string _key;  // 本用例唯一允许修改的注册键。
};

// 先停止再调用 watch 应直接返回 false，重复 stop 不应重新启动或抛出异常。
TEST_F(SvcWatcherStopTest, StopBeforeWatchIsStickyAndIdempotent) {
    auto watcher = makeWatcher("http://127.0.0.1:1");
    EXPECT_NO_THROW(watcher->stop());
    EXPECT_NO_THROW(watcher->stop());
    EXPECT_FALSE(watcher->watch());
}

// 本地端口拒绝连接时，stop 应中断连接重试，初始化线程返回 false 并可回收。
TEST_F(SvcWatcherStopTest, CancelsConnectionRetry) {
    WatchSession session(makeWatcher("http://127.0.0.1:1"));
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    const auto begin = std::chrono::steady_clock::now();
    session.stopAndJoin();
    EXPECT_LT(std::chrono::steady_clock::now() - begin, std::chrono::seconds(2));
    EXPECT_FALSE(session.started());
}

// 不可达地址上的在途 RPC 也应受截止时间约束，stop 加 join 不应无限等待。
TEST_F(SvcWatcherStopTest, BoundsInflightRpcWhenEndpointIsUnreachable) {
    WatchSession session(makeWatcher("http://192.0.2.1:2379"));
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    const auto begin = std::chrono::steady_clock::now();
    session.stopAndJoin();
    EXPECT_LT(std::chrono::steady_clock::now() - begin, std::chrono::seconds(3));
    EXPECT_FALSE(session.started());
}

// 多个控制线程同时 stop 应安全串行化，均能返回，且初始化不能在停止后重新开始。
TEST_F(SvcWatcherStopTest, ConcurrentStopCallsAreIdempotent) {
    WatchSession session(makeWatcher("http://127.0.0.1:1"));
    std::vector<std::future<void>> stops;
    for (int index = 0; index < 4; ++index) {
        stops.push_back(std::async(std::launch::async, [&session] { session.watcher().stop(); }));
    }
    for (auto& stop : stops) {
        EXPECT_NO_THROW(stop.get());
    }
    session.stopAndJoin();
    EXPECT_FALSE(session.started());
}

// 启动线程尚未执行或刚执行时发出 stop，停止请求均不应丢失或造成 join 卡死。
TEST_F(SvcWatcherStopTest, DoesNotLoseStopDuringStartupRaces) {
    for (int index = 0; index < 16; ++index) {
        WatchSession session(makeWatcher("http://127.0.0.1:1"));
        if (index % 2 == 0) {
            std::this_thread::yield();
        }
        session.stopAndJoin();
        EXPECT_FALSE(session.started());
    }
}

// 读取初始快照应通知已有节点，重复 watch 不应创建第二个监控或重复通知快照。
TEST_F(SvcWatcherLiveTest, PreservesSnapshotAndAvoidsDuplicateWatch) {
    std::atomic<int> online{0};
    put();
    WatchSession session(makeWatcher(_address, [this, &online](std::string name, std::string) {
        if (name == _service) {
            ++online;
        }
    }));
    ASSERT_TRUE(session.started());
    EXPECT_EQ(online.load(), 1);
    EXPECT_TRUE(session.watcher().watch());
    EXPECT_EQ(online.load(), 1);
    session.stopAndJoin();
    EXPECT_FALSE(session.watcher().watch());
}

// 监控正常启动后，应继续正确分派上线、下线事件，stop 后不再通知新的节点变化。
TEST_F(SvcWatcherLiveTest, DeliversEventsAndStopsFurtherCallbacks) {
    std::atomic<int> online{0};
    std::atomic<int> offline{0};
    WatchSession session(makeWatcher(_address, [this, &online](std::string name, std::string) {
        if (name == _service) {
            ++online;
        }
    }, [this, &offline](std::string name, std::string) {
        if (name == _service) {
            ++offline;
        }
    }));
    ASSERT_TRUE(session.started());
    put();
    ASSERT_TRUE(waitFor(online, 1));
    ASSERT_TRUE(_client->rm(_key).is_ok());
    ASSERT_TRUE(waitFor(offline, 1));
    session.stopAndJoin();
    put("127.0.0.1:57322");
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_EQ(online.load(), 1);
    EXPECT_EQ(offline.load(), 1);
}

// 用户事件回调尚未返回时，stop 必须等待该回调退出，不能提前宣称监控已经停止。
TEST_F(SvcWatcherLiveTest, StopWaitsForActiveEventCallback) {
    std::promise<void> entered;
    auto enteredFuture = entered.get_future();
    std::promise<void> release;
    auto released = release.get_future().share();
    WatchSession session(makeWatcher(_address, [this, &entered, released](std::string name, std::string) {
        if (name == _service) {
            entered.set_value();
            released.wait();
        }
    }));
    ReleaseGate gate(release);
    ASSERT_TRUE(session.started());
    put();
    ASSERT_EQ(enteredFuture.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    auto stopping = std::async(std::launch::async, [&session] { session.watcher().stop(); });
    EXPECT_EQ(stopping.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
    gate.release();
    EXPECT_EQ(stopping.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    EXPECT_NO_THROW(stopping.get());
    session.stopAndJoin();
}

// stop 发生在初始快照回调中途时，应等待快照回调结束，且不再建立事件监控。
TEST_F(SvcWatcherLiveTest, StopWaitsForSnapshotAndPreventsPublishingWatcher) {
    put();
    std::promise<void> entered;
    auto enteredFuture = entered.get_future();
    std::promise<void> release;
    auto released = release.get_future().share();
    WatchSession session(makeWatcher(_address, [this, &entered, released](std::string name, std::string) {
        if (name == _service) {
            entered.set_value();
            released.wait();
        }
    }));
    ReleaseGate gate(release);
    ASSERT_EQ(enteredFuture.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    auto stopping = std::async(std::launch::async, [&session] { session.watcher().stop(); });
    EXPECT_EQ(stopping.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
    gate.release();
    EXPECT_NO_THROW(stopping.get());
    session.stopAndJoin();
    EXPECT_FALSE(session.started());
}

// 活跃监控上的并发 stop 只能安全取消一次，所有控制线程返回后不得再有业务回调。
TEST_F(SvcWatcherLiveTest, SerializesConcurrentCancellationOfActiveWatcher) {
    WatchSession session(makeWatcher(_address));
    ASSERT_TRUE(session.started());
    std::vector<std::future<void>> stops;
    for (int index = 0; index < 4; ++index) {
        stops.push_back(std::async(std::launch::async, [&session] { session.watcher().stop(); }));
    }
    for (auto& stop : stops) {
        EXPECT_NO_THROW(stop.get());
    }
    session.stopAndJoin();
    EXPECT_FALSE(session.watcher().watch());
}

// 事件回调内部调用 stop 会自等待，应在触及底层 Cancel 前明确拒绝。
TEST_F(SvcWatcherLiveTest, RejectsStopFromEventCallback) {
    std::atomic<int> rejected{0};
    bitesvc::SvcWatcher* target = nullptr;
    auto watcher = makeWatcher(_address, [this, &target, &rejected](std::string name, std::string) {
        if (name == _service) {
            try {
                target->stop();
            } catch (const std::logic_error&) {
                ++rejected;
            }
        }
    });
    target = watcher.get();
    WatchSession session(std::move(watcher));
    ASSERT_TRUE(session.started());
    put();
    EXPECT_TRUE(waitFor(rejected, 1));
    session.stopAndJoin();
}

// 初始快照回调内部调用 stop 同样会自等待，应明确拒绝且不破坏后续控制线程停服。
TEST_F(SvcWatcherLiveTest, RejectsStopFromSnapshotCallback) {
    put();
    std::atomic<int> rejected{0};
    bitesvc::SvcWatcher* target = nullptr;
    auto watcher = makeWatcher(_address, [this, &target, &rejected](std::string name, std::string) {
        if (name == _service) {
            try {
                target->stop();
            } catch (const std::logic_error&) {
                ++rejected;
            }
        }
    });
    target = watcher.get();
    WatchSession session(std::move(watcher));
    ASSERT_TRUE(session.started());
    EXPECT_EQ(rejected.load(), 1);
    session.stopAndJoin();
}

// 初始回调抛异常时仍须发布初始化结束状态，后续 stop 不能永远等待 starting 标记。
TEST_F(SvcWatcherLiveTest, InitializationExceptionDoesNotBlockStop) {
    put();
    auto watcher = makeWatcher(_address, [this](std::string name, std::string) {
        if (name == _service) {
            throw std::runtime_error("受控的初始快照回调异常");
        }
    });
    EXPECT_THROW(watcher->watch(), std::runtime_error);
    EXPECT_NO_THROW(watcher->stop());
}

// 忘记手动调用 stop 的正常使用者销毁监控对象时，也应取消事件线程并停止通知。
TEST_F(SvcWatcherLiveTest, DestructorCancelsActiveWatcher) {
    std::atomic<int> online{0};
    auto watcher = makeWatcher(_address, [this, &online](std::string name, std::string) {
        if (name == _service) {
            ++online;
        }
    });
    ASSERT_TRUE(watcher->watch());
    watcher.reset();
    put();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_EQ(online.load(), 0);
}
}  // namespace
