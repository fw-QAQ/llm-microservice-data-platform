#include <cstdlib>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <etcd/SyncClient.hpp>

#include "notifyBusiness.h"
#include "notifyServer.h"
#include "notifyService.pb.h"
#include "testSupport.h"
#include "utils.h"

namespace notifyService {
namespace test {
namespace {

class NotifyServerTest : public testing::Test {
protected:
    void SetUp() override { initLog(); }

    RegisterCenterConfig config() {
        const char* endpoint = std::getenv("ETCD_TEST_ENDPOINT");
        RegisterCenterConfig settings;
        settings._etcdAddr = endpoint ? endpoint : "http://dev-etcd:2379";
        settings._serviceName = "notifyTest_" + chat2Data::Utils::uuid();
        settings._serviceAddr = "127.0.0.1:9002";
        return settings;
    }
};

TEST_F(NotifyServerTest, RejectsInvalidListeningPortsAndQueueCapacity) {
    NotifyServer unbuiltServer;
    EXPECT_FALSE(unbuiltServer.isRunning());
    EXPECT_THROW(unbuiltServer.start(), std::logic_error);

    NotifyServerBuilder builder;
    builder.setRegisterCenterConfig(config()).setMailConfig(mailSettings()).setPort(-1);
    EXPECT_THROW(builder.build(), std::invalid_argument);
    builder.setPort(65536);
    EXPECT_THROW(builder.build(), std::invalid_argument);
    builder.setPort(0).setQueueCapacity(0);
    expectError([&] { builder.build(); }, chat2Data::ErrorCode::NOTIFY_INVALID_ARGUMENT);
}

TEST_F(NotifyServerTest, RegistersRealRpcDeliversBothEmailsAndDrainsOnDestruction) {
    // 初始化 CURL 早于其他测试线程，测试 SMTP 与服务线程均在之后创建。
    NotifyBusiness runtime(mailSettings());
    auto settings = config();
    etcd::SyncClient registry(settings._etcdAddr);
    registry.set_grpc_timeout(std::chrono::seconds(2));
    ASSERT_TRUE(registry.head().is_ok()) << "测试需要可用的 Etcd，可设置 ETCD_TEST_ENDPOINT";
    SmtpServer smtp;
    std::string key;
    std::weak_ptr<NotifyServer> serverLifetime;
    {
        NotifyServerBuilder builder;
        auto server = builder.setPort(0).setRegisterCenterConfig(settings)
            .setMailConfig(mailSettings(smtp.url())).build();
        // 启动入口应立即返回，主函数负责等待信号；返回后 RPC 仍可接收两类邮件请求。
        EXPECT_NO_THROW(server->start());
        EXPECT_TRUE(server->isRunning());
        serverLifetime = server;
        EXPECT_EQ(builder.build(), server);
        EXPECT_THROW(builder.setPort(1), std::logic_error);
        const auto nodes = registry.ls("/" + settings._serviceName + "/");
        ASSERT_TRUE(nodes.is_ok());
        ASSERT_EQ(nodes.values().size(), 1U);
        EXPECT_EQ(nodes.values()[0].as_string(), settings._serviceAddr);
        key = nodes.keys()[0];

        brpc::Channel channel;
        brpc::ChannelOptions options;
        options.timeout_ms = 2000;
        options.max_retry = 0;
        ASSERT_EQ(channel.Init(("127.0.0.1:" + std::to_string(server->getPort())).c_str(), &options), 0);
        chat2Data::notifyService::NotifyService_Stub stub(&channel);
        chat2Data::notifyService::SendVerifyCodeRequest verify;
        verify.set_request_id("verify-rpc");
        verify.set_email("verify@example.com");
        verify.set_code("000123");
        chat2Data::notifyService::SendVerifyCodeResponse verified;
        brpc::Controller first;
        stub.SendVerifyCode(&first, &verify, &verified, nullptr);
        EXPECT_FALSE(first.Failed()) << first.ErrorText();
        EXPECT_EQ(verified.error_code(), 0);
        EXPECT_EQ(verified.request_id(), "verify-rpc");

        chat2Data::notifyService::SendEmailRequest normal;
        normal.set_request_id("normal-rpc");
        normal.set_to_email("normal@example.com");
        normal.set_subject("统计报告");
        normal.set_content("<h1>HTML 报告</h1>");
        chat2Data::notifyService::SendEmailResponse response;
        brpc::Controller second;
        stub.SendEmail(&second, &normal, &response, nullptr);
        EXPECT_FALSE(second.Failed()) << second.ErrorText();
        EXPECT_EQ(response.error_code(), 0);
        EXPECT_EQ(response.request_id(), "normal-rpc");

        // 构建器仍持有服务器；两者退出作用域后，析构须停止 RPC 并排空邮件任务。
        server.reset();
        EXPECT_FALSE(serverLifetime.expired());
    }
    EXPECT_TRUE(serverLifetime.expired());
    ASSERT_TRUE(smtp.waitFor(2));
    EXPECT_EQ(smtp.messages().size(), 2U);
    // 仅清理本测试创建的键；停服等待期间租约可能已自然过期，键不存在也表示清理完成。
    const auto cleanup = registry.rm(key);
    EXPECT_TRUE(cleanup.is_ok() || cleanup.error_code() == etcd::ERROR_KEY_NOT_FOUND)
        << cleanup.error_code() << ": " << cleanup.error_message();
}

TEST_F(NotifyServerTest, RollsBackOnPortConflictAndAllowsReconfiguration) {
    // 独占本机端口但不启动外部进程，失败必须在联系注册中心之前完成。
    boost::asio::io_context context;
    boost::asio::ip::tcp::acceptor occupied(context,
        boost::asio::ip::tcp::endpoint(boost::asio::ip::address_v4::loopback(), 0));
    auto settings = config();
    NotifyServerBuilder builder;
    builder.setPort(occupied.local_endpoint().port()).setRegisterCenterConfig(settings).setMailConfig(mailSettings());
    EXPECT_THROW(builder.build(), std::runtime_error);
    EXPECT_NO_THROW(builder.setPort(0));
}

}  // namespace
}  // namespace test
}  // namespace notifyService
