#include "chat2ExcelServer.h"
#include <httplib.h>
#include <gtest/gtest.h>
#include <gflags/gflags.h>

#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>

DECLARE_string(host);
DECLARE_int32(port);

namespace {
int availablePort() {
    httplib::Server reservation;
    const int port = FLAGS_port == 0
        ? reservation.bind_to_any_port(FLAGS_host)
        : (reservation.bind_to_port(FLAGS_host, FLAGS_port) ? FLAGS_port : -1);
    if (port < 1) throw std::runtime_error("Cannot reserve a test port");
    // httplib 0.18 的默认析构不释放仅绑定的 socket，须经监听/停止流程。
    std::thread listener([&reservation] { reservation.listen_after_bind(); });
    reservation.wait_until_ready();
    reservation.stop();
    listener.join();
    return port;
}

void expectHealthy(int port) {
    httplib::Client client(FLAGS_host, port);
    client.set_connection_timeout(1);
    client.set_read_timeout(1);
    auto result = client.Get("/health");
    ASSERT_TRUE(result);
    EXPECT_EQ(result->status, 200);
    EXPECT_EQ(result->body, "{\"status\":\"healthy\"}");
    EXPECT_EQ(result->get_header_value("Content-Type"), "application/json; charset=utf-8");
    auto missing = client.Get("/missing");
    ASSERT_TRUE(missing);
    EXPECT_EQ(missing->status, 404);
}
} // namespace

TEST(Chat2ExcelServer, UnhealthyStatusCanBeReportedAndRecovered) {
    const int port = availablePort();
    Chat2ExcelServer server(FLAGS_host, port);
    // 业务尚未就绪时就设置故障状态，启动监听不应覆盖它。
    server.setHealthy(false);
    ASSERT_TRUE(server.startServer());
    EXPECT_TRUE(server.isRunning());
    httplib::Client client(FLAGS_host, port);
    client.set_connection_timeout(1);
    client.set_read_timeout(1);
    auto unhealthy = client.Get("/health");
    ASSERT_TRUE(unhealthy);
    EXPECT_EQ(unhealthy->status, 503);
    EXPECT_EQ(unhealthy->body, "{\"status\":\"unhealthy\"}");
    EXPECT_EQ(unhealthy->get_header_value("Content-Type"), "application/json; charset=utf-8");

    server.setHealthy(true);
    expectHealthy(port);
    // 运行中的业务故障也必须立即反映为 503，而非停止 HTTP 服务。
    server.setHealthy(false);
    unhealthy = client.Get("/health");
    ASSERT_TRUE(unhealthy);
    EXPECT_EQ(unhealthy->status, 503);
    EXPECT_EQ(unhealthy->body, "{\"status\":\"unhealthy\"}");
    EXPECT_TRUE(server.isRunning());

    server.stopServer();
    ASSERT_TRUE(server.startServer());
    unhealthy = client.Get("/health");
    ASSERT_TRUE(unhealthy);
    EXPECT_EQ(unhealthy->status, 503);
    server.setHealthy(true);
    expectHealthy(port);
}

TEST(Chat2ExcelServer, HealthRepeatedStartStopAndRestart) {
    const int port = availablePort();
    Chat2ExcelServer server(FLAGS_host, port);
    EXPECT_FALSE(server.isRunning());
    server.stopServer();
    ASSERT_TRUE(server.startServer());
    EXPECT_TRUE(server.isRunning());
    EXPECT_FALSE(server.startServer());
    expectHealthy(port);
    server.stopServer();
    EXPECT_FALSE(server.isRunning());
    server.stopServer();
    httplib::Client client(FLAGS_host, port);
    client.set_connection_timeout(1);
    EXPECT_FALSE(client.Get("/health"));
    ASSERT_TRUE(server.startServer());
    expectHealthy(port);
    server.stopServer();
}

TEST(Chat2ExcelServer, BindFailureCanBeRetried) {
    const int port = availablePort();
    auto reservation = std::make_unique<Chat2ExcelServer>(FLAGS_host, port);
    ASSERT_TRUE(reservation->startServer());
    Chat2ExcelServer server(FLAGS_host, port);
    EXPECT_THROW(server.startServer(), std::runtime_error);
    EXPECT_FALSE(server.isRunning());
    reservation.reset();
    ASSERT_TRUE(server.startServer());
    expectHealthy(port);
}

TEST(Chat2ExcelServer, DestructorStopsWorkerAndReleasesPort) {
    const int port = availablePort();
    {
        Chat2ExcelServer server(FLAGS_host, port);
        ASSERT_TRUE(server.startServer());
        expectHealthy(port);
    }
    Chat2ExcelServer next(FLAGS_host, port);
    ASSERT_TRUE(next.startServer());
    expectHealthy(port);
}

TEST(Chat2ExcelServer, ConcurrentLifecycleOperations) {
    Chat2ExcelServer server(FLAGS_host, availablePort());
    std::vector<std::thread> callers;
    for (int i = 0; i < 4; ++i) {
        callers.emplace_back([&server] {
            for (int attempt = 0; attempt < 2; ++attempt) {
                server.startServer();
                server.stopServer();
            }
        });
    }
    for (auto& caller : callers) caller.join();
    EXPECT_FALSE(server.isRunning());
}

TEST(Chat2ExcelServer, InvalidConfigurationIsRejected) {
    EXPECT_THROW(Chat2ExcelServer("", 9000), std::invalid_argument);
    EXPECT_THROW(Chat2ExcelServer("127.0.0.1", 0), std::invalid_argument);
    EXPECT_THROW(Chat2ExcelServer("127.0.0.1", 65536), std::invalid_argument);
}
