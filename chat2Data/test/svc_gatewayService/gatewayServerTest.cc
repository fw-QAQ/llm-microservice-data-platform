#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <sys/socket.h>
#include <unistd.h>

#include <bite_scaffold/log.h>
#include <etcd/SyncClient.hpp>
#include <gtest/gtest.h>
#include <httplib.h>
#include <spdlog/sinks/base_sink.h>

#include "gatewayServer.h"

namespace {
using GatewayService::GatewayServer;
using GatewayService::GatewayServerBuilder;
using namespace std::chrono_literals;

/** @brief 在线程安全的日志容器中观察真实的重连、节点通知和线程回收。 */
class LogRecorder final : public spdlog::sinks::base_sink<std::mutex> {
public:
    std::size_t count(const std::string& text) {
        std::lock_guard<std::mutex> lock(mutex_);
        return static_cast<std::size_t>(std::count_if(_messages.begin(), _messages.end(),
            [&text](const std::string& value) { return value.find(text) != std::string::npos; }));
    }

private:
    void sink_it_(const spdlog::details::log_msg& message) override {
        _messages.emplace_back(message.payload.data(), message.payload.size());
    }
    void flush_() override {}
    std::vector<std::string> _messages;  // 本用例的日志，由基类互斥锁保护。
};

/** @brief 管理本进程专用的 Etcd 键，断言提前返回时也清理测试节点。 */
class EtcdNode {
public:
    EtcdNode() : client(endpoint()), service("codexGatewayStop_" + std::to_string(::getpid())),
                 key("/" + service + "/node") {
        client.set_grpc_timeout(2s);
    }
    ~EtcdNode() {
        try {
            client.rm(key);
        } catch (...) {
            // 正常路径显式检查删除结果；清理异常不覆盖原测试结果。
        }
    }
    static std::string endpoint() {
        const auto* value = std::getenv("ETCD_TEST_ENDPOINT");
        return value ? value : "http://dev-etcd:2379";
    }
    etcd::SyncClient client;  // 发送节点变更的测试控制客户端。
    std::string service;  // 当前进程专用服务名称，避免影响其他服务。
    std::string key;  // 只清理此键，不批量删除 Etcd 数据。
};

/** @brief 通过真实监听独占测试端口，退出时停止服务器并回收线程。 */
class PortOwner {
public:
    explicit PortOwner(int port = 0) {
        _server.new_task_queue = [] { return new httplib::ThreadPool(1); };
        _server.set_socket_options([](socket_t socket) {
            const int enabled = 1;
            ::setsockopt(socket, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled));
        });
        _port = port == 0 ? _server.bind_to_any_port("127.0.0.1")
                          : (_server.bind_to_port("127.0.0.1", port) ? port : -1);
        if (_port <= 0) {
            throw std::runtime_error("无法占用测试端口");
        }
        _thread = std::thread([this] { _server.listen_after_bind(); });
        _server.wait_until_ready();
    }
    ~PortOwner() {
        _server.stop();
        _thread.join();
    }
    int port() const { return _port; }

private:
    httplib::Server _server;  // 测试专用端口占用器。
    std::thread _thread;  // 由辅助对象负责停止和回收的监听线程。
    int _port = 0;  // 实际监听端口。
};

class GatewayServerTest : public ::testing::Test {
protected:
    void SetUp() override {
        _logs = std::make_shared<LogRecorder>();
        bitelog::g_logger = std::make_shared<spdlog::logger>("gatewayServerTest", _logs);
        bitelog::g_logger->set_level(spdlog::level::info);
    }
    bool waitFor(const std::string& text, std::size_t expected = 1) {
        const auto deadline = std::chrono::steady_clock::now() + 4s;
        while (std::chrono::steady_clock::now() < deadline) {
            if (_logs->count(text) >= expected) {
                return true;
            }
            std::this_thread::sleep_for(10ms);
        }
        return false;
    }
    void expectHealthy(const std::shared_ptr<GatewayServer>& server) {
        httplib::Client client("127.0.0.1", server->getPort());
        client.set_connection_timeout(1, 0);
        client.set_read_timeout(1, 0);
        const auto response = client.Get("/health");
        ASSERT_TRUE(response);
        EXPECT_EQ(response->status, 200);
    }
    std::shared_ptr<LogRecorder> _logs;  // 当前用例的运行日志观察器。
};

// Builder 仍然存活时 stop 也应停止 Etcd 重试；重复 stop 只能回收一轮监控。
TEST_F(GatewayServerTest, StopCancelsDiscoveryWhileBuilderLives) {
    GatewayServerBuilder builder;
    auto server = builder.setHttpServer("127.0.0.1", 0)
        .setServiceDiscovery("http://127.0.0.1:1", {"userService"}).build();
    ASSERT_TRUE(waitFor("Etcd 连接失败"));
    server->stop();
    EXPECT_FALSE(server->isRunning());
    const auto retries = _logs->count("Etcd 连接失败");
    server->stop();
    server.reset();
    std::this_thread::sleep_for(1200ms);
    EXPECT_EQ(_logs->count("Etcd 连接失败"), retries);
    EXPECT_EQ(_logs->count("服务发现监控和初始化线程已回收"), 1U);
}

// 地址不可达的在途 RPC 应受超时约束，停止后 HTTP 和发现初始化线程均应结束。
TEST_F(GatewayServerTest, StopBoundsUnreachableEtcdInitialization) {
    GatewayServerBuilder builder;
    auto server = builder.setHttpServer("127.0.0.1", 0)
        .setServiceDiscovery("http://192.0.2.1:2379", {"userService"}).build();
    std::this_thread::sleep_for(100ms);
    const auto before = std::chrono::steady_clock::now();
    server->stop();
    EXPECT_LT(std::chrono::steady_clock::now() - before, 3s);
    EXPECT_FALSE(server->isRunning());
    EXPECT_EQ(_logs->count("服务发现监控和初始化线程已回收"), 1U);
}

// 同一服务器连续启停三轮，每轮应重新发现服务、恢复 HTTP，且重复 build 复用同一实例。
TEST_F(GatewayServerTest, RestartsDiscoveryAndHttpOnSameInstance) {
    GatewayServerBuilder builder;
    auto server = builder.setHttpServer("127.0.0.1", 0)
        .setServiceDiscovery("http://127.0.0.1:1", {"userService"}).build();
    for (std::size_t round = 1; round <= 3; ++round) {
        ASSERT_TRUE(server->start());
        ASSERT_TRUE(waitFor("Etcd 连接失败", round));
        expectHealthy(server);
        server->stop();
        EXPECT_EQ(_logs->count("服务发现监控和初始化线程已回收"), round);
        if (round < 3) {
            EXPECT_EQ(builder.build(), server);
        }
    }
    EXPECT_EQ(_logs->count("服务发现和信道管理器已重建"), 2U);
}

// 多个控制线程并发 stop 只能回收一轮资源，所有调用返回后服务器应已停止。
TEST_F(GatewayServerTest, ConcurrentStopsAreCompleteAndIdempotent) {
    GatewayServerBuilder builder;
    auto server = builder.setHttpServer("127.0.0.1", 0)
        .setServiceDiscovery("http://127.0.0.1:1", {"userService"}).build();
    std::vector<std::thread> controls;
    for (int index = 0; index < 4; ++index) {
        controls.emplace_back([server] { server->stop(); });
    }
    for (auto& control : controls) {
        control.join();
    }
    EXPECT_FALSE(server->isRunning());
    EXPECT_EQ(_logs->count("服务发现监控和初始化线程已回收"), 1U);
}

// 没有显式调用 stop 时，最后一个所有者销毁服务器也应执行相同的完整停止流程。
TEST_F(GatewayServerTest, DestructionPerformsFullStop) {
    {
        GatewayServerBuilder builder;
        auto server = builder.setHttpServer("127.0.0.1", 0)
            .setServiceDiscovery("http://127.0.0.1:1", {"userService"}).build();
        ASSERT_TRUE(waitFor("Etcd 连接失败"));
    }
    EXPECT_EQ(_logs->count("服务发现监控和初始化线程已回收"), 1U);
}

// 重启时端口被占用，应取消本轮监控；释放端口后再次 start 应完整恢复。
TEST_F(GatewayServerTest, FailedRestartRollsBackDiscoveryAndCanRetry) {
    auto owner = std::make_unique<PortOwner>();
    const int port = owner->port();
    owner.reset();
    GatewayServerBuilder builder;
    auto server = builder.setHttpServer("127.0.0.1", port)
        .setServiceDiscovery("http://127.0.0.1:1", {"userService"}).build();
    server->stop();
    owner = std::make_unique<PortOwner>(port);
    EXPECT_FALSE(server->start());
    EXPECT_FALSE(server->isRunning());
    EXPECT_EQ(_logs->count("服务发现监控和初始化线程已回收"), 2U);
    owner.reset();
    ASSERT_TRUE(server->start());
    expectHealthy(server);
    server->stop();
    EXPECT_EQ(_logs->count("服务发现监控和初始化线程已回收"), 3U);
}

// 首次构建监听失败时也应停止服务发现，同一 Builder 在端口释放后可以重试。
TEST_F(GatewayServerTest, FailedBuildCleansDiscoveryBeforeRetry) {
    auto owner = std::make_unique<PortOwner>();
    const int port = owner->port();
    GatewayServerBuilder builder;
    builder.setHttpServer("127.0.0.1", port)
        .setServiceDiscovery("http://127.0.0.1:1", {"userService"});
    EXPECT_THROW(builder.build(), std::runtime_error);
    EXPECT_EQ(_logs->count("服务发现监控和初始化线程已回收"), 1U);
    owner.reset();
    auto server = builder.build();
    expectHealthy(server);
    server->stop();
}

// 停服期间节点变更不应产生通知；重启应读取新快照并恢复上线、下线事件处理。
TEST_F(GatewayServerTest, RestartReloadsSnapshotAndResumesLiveEvents) {
    EtcdNode node;
    ASSERT_TRUE(node.client.head().is_ok());
    const std::string first = "127.0.0.1:57321";
    const std::string second = "127.0.0.1:57322";
    const auto online = [&node](const std::string& address) {
        return "后端服务上线: " + node.service + "，地址: " + address;
    };
    ASSERT_TRUE(node.client.put(node.key, first).is_ok());
    GatewayServerBuilder builder;
    auto server = builder.setHttpServer("127.0.0.1", 0)
        .setServiceDiscovery(EtcdNode::endpoint(), {node.service}).build();
    ASSERT_TRUE(waitFor(online(first)));
    server->stop();
    ASSERT_TRUE(node.client.put(node.key, second).is_ok());
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(_logs->count(online(second)), 0U);
    ASSERT_TRUE(server->start());
    ASSERT_TRUE(waitFor(online(second)));
    expectHealthy(server);
    ASSERT_TRUE(node.client.rm(node.key).is_ok());
    ASSERT_TRUE(waitFor("后端服务下线: " + node.service + "，地址: " + second));
    server->stop();
    ASSERT_TRUE(node.client.put(node.key, first).is_ok());
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(_logs->count(online(first)), 1U);
    EXPECT_EQ(builder.build(), server);
    ASSERT_TRUE(waitFor(online(first), 2));
    server->stop();
    ASSERT_TRUE(node.client.rm(node.key).is_ok());
    EXPECT_EQ(_logs->count("服务发现监控和初始化线程已回收"), 3U);
}
}  // namespace
