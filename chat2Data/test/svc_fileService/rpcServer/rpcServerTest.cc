#include <chrono>
#include <cstdlib>

#include <bite_scaffold/etcd.h>
#include <boost/asio.hpp>
#include <brpc/channel.h>
#include <brpc/controller.h>

#include "fileServer.h"
#include "fileServerBuilder.h"
#include "fileService.pb.h"
#include "testSupport.h"
#include "utils.h"

namespace fileService {
namespace test {

using RpcServerTest = DataTest;
using chat2Data::ErrorCode;

TEST_F(RpcServerTest, StartsRegistersServesRpcAndReleasesPort) {
    RegisterCenterConfig registryConfig;
    const char* endpoint = std::getenv("ETCD_TEST_ENDPOINT");
    registryConfig._etcdAddr = endpoint ? endpoint : "http://dev-etcd:2379";
    registryConfig._serviceName = "fileTest_" + chat2Data::Utils::uuid();
    registryConfig._serviceAddr = "127.0.0.1:9004";
    etcd::SyncClient registry(registryConfig._etcdAddr);
    registry.set_grpc_timeout(std::chrono::seconds(2));
    ASSERT_TRUE(registry.head().is_ok());
    const auto file = makeFile();
    int port = 0;
    std::string registryKey;
    std::weak_ptr<FileServer> lifetime;
    {
        bitefdfs::fdfs_settings fdfs;
        const char* tracker = std::getenv("FDFS_TEST_TRACKER");
        fdfs.trackers = {tracker ? tracker : "dev-tracker:22122"};
        fdfs.connect_timeout = 2;
        fdfs.network_timeout = 3;
        FileServerBuilder builder;
        auto server = builder.setMysqlConfig(_mysqlConfig).setRedisConfig(_redisConfig).setFastDFSConfig(fdfs)
            .setPort(0).setRegisterCenterConfig(registryConfig).setEtcdAddr(registryConfig._etcdAddr).build();
        ASSERT_TRUE(server);
        lifetime = server;
        EXPECT_NO_THROW(server->start());
        EXPECT_TRUE(server->isRunning());
        port = server->getPort();
        ASSERT_GT(port, 0);
        EXPECT_EQ(builder.build(), server);
        expectError([&] { builder.setPort(1); }, ErrorCode::FILE_INVALID_ARGUMENT);
        const auto nodes = registry.ls("/" + registryConfig._serviceName + "/");
        ASSERT_TRUE(nodes.is_ok());
        ASSERT_EQ(nodes.values().size(), 1U);
        registryKey = nodes.keys().front();
        EXPECT_EQ(nodes.values().front().as_string(), registryConfig._serviceAddr);

        brpc::Channel channel;
        brpc::ChannelOptions options;
        options.timeout_ms = 3000;
        options.max_retry = 0;
        ASSERT_EQ(channel.Init(("127.0.0.1:" + std::to_string(port)).c_str(), &options), 0);
        chat2Data::fileService::FileService_Stub stub(&channel);
        chat2Data::fileService::GetFileInfoRequest request;
        request.set_request_id("real-file-rpc");
        request.set_user_id(_userId);
        request.set_file_id(file._fileId);
        chat2Data::fileService::GetFileInfoResponse response;
        brpc::Controller controller;
        stub.GetFileInfo(&controller, &request, &response, nullptr);
        ASSERT_FALSE(controller.Failed()) << controller.ErrorText();
        EXPECT_EQ(response.error_code(), 0);
        EXPECT_EQ(response.request_id(), "real-file-rpc");
        EXPECT_EQ(response.result().file_name(), file._fileName);
        server.reset();
        EXPECT_FALSE(lifetime.expired());
    }
    EXPECT_TRUE(lifetime.expired());
    boost::asio::io_context context;
    boost::asio::ip::tcp::acceptor available(context,
        boost::asio::ip::tcp::endpoint(boost::asio::ip::address_v4::loopback(), static_cast<unsigned short>(port)));
    EXPECT_TRUE(available.is_open());
    const auto cleanup = registry.rm(registryKey);
    EXPECT_TRUE(cleanup.is_ok() || cleanup.error_code() == etcd::ERROR_KEY_NOT_FOUND);
}

TEST_F(RpcServerTest, EmptyServerAndInvalidPortHaveDefinedErrors) {
    FileServer server;
    EXPECT_FALSE(server.isRunning());
    EXPECT_EQ(server.getPort(), 0);
    expectError([&] { server.start(); }, ErrorCode::FILE_SERVER_NOT_RUNNING);
    FileServerBuilder builder;
    builder.setPort(-1);
    expectError([&] { builder.build(); }, ErrorCode::FILE_INVALID_ARGUMENT);
}

TEST_F(RpcServerTest, InvalidFastDfsConfigurationThrowsInsteadOfAborting) {
    FileServerBuilder builder;
    builder.setMysqlConfig(_mysqlConfig).setRedisConfig(_redisConfig);
    expectError([&] { builder.build(); }, ErrorCode::FILE_FDFS_ERROR);
}

TEST_F(RpcServerTest, BindFailureReleasesFastDfsAndAllowsBuilderRetry) {
    boost::asio::io_context context;
    boost::asio::ip::tcp::acceptor occupied(context,
        boost::asio::ip::tcp::endpoint(boost::asio::ip::address_v4::loopback(), 0));
    bitefdfs::fdfs_settings fdfs;
    const char* tracker = std::getenv("FDFS_TEST_TRACKER");
    fdfs.trackers = {tracker ? tracker : "dev-tracker:22122"};
    fdfs.connect_timeout = 2;
    fdfs.network_timeout = 3;
    FileServerBuilder builder;
    builder.setMysqlConfig(_mysqlConfig).setRedisConfig(_redisConfig).setFastDFSConfig(fdfs)
        .setPort(occupied.local_endpoint().port());
    expectError([&] { builder.build(); }, ErrorCode::FILE_RPC_START_ERROR);
    // 第二次仍能正常走到监听失败，说明失败实例未缓存，也未留下 SDK/服务器所有权。
    expectError([&] { builder.build(); }, ErrorCode::FILE_RPC_START_ERROR);
}

}  // namespace test
}  // namespace fileService
