#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <utility>

#include <boost/asio.hpp>
#include <brpc/channel.h>
#include <brpc/controller.h>
#include <etcd/SyncClient.hpp>

#include "excelParseService.pb.h"
#include "excelParserServer.h"
#include "testSupport.h"
#include "utils.h"

namespace excelParserService {
namespace test {
namespace {

TEST_F(WorkbookTest, RejectsInvalidPortAndUnbuiltStart) {
    ExcelParserServer unbuilt;
    EXPECT_FALSE(unbuilt.isRunning());
    EXPECT_EQ(unbuilt.getPort(), 0);
    expectError([&] { unbuilt.start(); }, chat2Data::ErrorCode::EXCEL_SERVER_NOT_RUNNING);
    ExcelParserServerBuilder builder;
    builder.setPort(-1);
    expectError([&] { builder.build(); }, chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
    builder.setPort(65536);
    expectError([&] { builder.build(); }, chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
}

TEST_F(WorkbookTest, RollsBackPortConflictBeforeContactingRegistry) {
    boost::asio::io_context context;
    boost::asio::ip::tcp::acceptor occupied(context,
        boost::asio::ip::tcp::endpoint(boost::asio::ip::address_v4::loopback(), 0));
    ExcelParserServerBuilder builder;
    builder.setPort(occupied.local_endpoint().port()).setFastDFSConfig(fastDfsTestConfig());
    expectError([&] { builder.build(); }, chat2Data::ErrorCode::EXCEL_RPC_START_ERROR);
    EXPECT_NO_THROW(builder.setPort(0));
}

TEST_F(WorkbookTest, RegistersServiceServesBothRpcsAndReleasesListeningPort) {
    namespace rpc = chat2Data::excelParseService;
    RegisterCenterConfig config;
    config._etcdAddr = std::getenv("ETCD_TEST_ENDPOINT") ? std::getenv("ETCD_TEST_ENDPOINT") : "http://dev-etcd:2379";
    config._serviceName = "excelTest_" + chat2Data::Utils::uuid();
    config._serviceAddr = "127.0.0.1:9003";
    etcd::SyncClient registry(config._etcdAddr);
    registry.set_grpc_timeout(std::chrono::seconds(2));
    ASSERT_TRUE(registry.head().is_ok()) << "真实服务器测试需要 Etcd，可通过 ETCD_TEST_ENDPOINT 指定";
    std::string registryKey;
    int port = 0;
    std::weak_ptr<ExcelParserServer> lifetime;
    {
        const std::string tempRoot = _directory + "/serverRequests";
        ExcelParserServerBuilder builder;
        auto server = builder.setPort(0).setRegisterCenterConfig(config).setFastDFSConfig(fastDfsTestConfig())
            .setTempDirectory(tempRoot).build();
        FastDfsFile uploadedFile(_fileContent);
        _fdfsFileId = uploadedFile.getId();
        ASSERT_TRUE(std::filesystem::remove(_filePath));
        lifetime = server;
        EXPECT_NO_THROW(server->start());
        EXPECT_TRUE(server->isRunning());
        port = server->getPort();
        ASSERT_GT(port, 0);
        EXPECT_EQ(builder.build(), server);
        expectError([&] { builder.setPort(1); }, chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
        expectError([&] { builder.setTempDirectory(_directory); }, chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
        expectError([&] { builder.setRegisterCenterConfig(config); }, chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
        expectError([&] { builder.setFastDFSConfig(fastDfsTestConfig()); },
            chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
        const auto nodes = registry.ls("/" + config._serviceName + "/");
        ASSERT_TRUE(nodes.is_ok());
        ASSERT_EQ(nodes.values().size(), 1U);
        registryKey = nodes.keys()[0];
        EXPECT_EQ(nodes.values()[0].as_string(), config._serviceAddr);

        brpc::Channel channel;
        brpc::ChannelOptions options;
        options.timeout_ms = 3000;
        options.max_retry = 0;
        ASSERT_EQ(channel.Init(("127.0.0.1:" + std::to_string(port)).c_str(), &options), 0);
        rpc::ExcelParserService_Stub stub(&channel);
        rpc::GetWorksheetsRequest names;
        names.set_request_id("names-over-rpc");
        names.set_fdfs_file_id(_fdfsFileId);
        rpc::GetWorksheetsResponse listed;
        brpc::Controller first;
        stub.GetWorksheets(&first, &names, &listed, nullptr);
        ASSERT_FALSE(first.Failed()) << first.ErrorText();
        EXPECT_EQ(listed.error_code(), 0);
        EXPECT_EQ(listed.request_id(), "names-over-rpc");
        EXPECT_EQ(listed.worksheets_size(), 2);
        EXPECT_TRUE(std::filesystem::is_empty(tempRoot));

        rpc::ParseExcelRequest parse;
        parse.set_request_id("parse-over-rpc");
        parse.set_fdfs_file_id(_fdfsFileId);
        parse.add_worksheets("数据");
        rpc::ParseExcelResponse result;
        brpc::Controller second;
        stub.ParseExcel(&second, &parse, &result, nullptr);
        ASSERT_FALSE(second.Failed()) << second.ErrorText();
        EXPECT_EQ(result.error_code(), 0);
        EXPECT_EQ(result.request_id(), "parse-over-rpc");
        ASSERT_EQ(result.worksheets_size(), 1);
        EXPECT_EQ(result.worksheets(0).total_rows(), 3);
        EXPECT_EQ(result.worksheets(0).columns(3).type(), "DATE");
        EXPECT_TRUE(std::filesystem::is_empty(tempRoot));

        parse.add_worksheets("不存在");
        second.Reset();
        stub.ParseExcel(&second, &parse, &result, nullptr);
        EXPECT_FALSE(second.Failed()) << second.ErrorText();
        EXPECT_EQ(result.error_code(), static_cast<int>(chat2Data::ErrorCode::EXCEL_WORKSHEET_NOT_FOUND));
        EXPECT_EQ(result.worksheets_size(), 0);
        EXPECT_TRUE(std::filesystem::is_empty(tempRoot));
        parse.clear_fdfs_file_id();
        second.Reset();
        stub.ParseExcel(&second, &parse, &result, nullptr);
        EXPECT_FALSE(second.Failed()) << second.ErrorText();
        EXPECT_EQ(result.error_code(), static_cast<int>(chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT));
        EXPECT_EQ(result.worksheets_size(), 0);
        EXPECT_TRUE(std::filesystem::is_empty(tempRoot));
        server.reset();
        EXPECT_FALSE(lifetime.expired());
    }
    EXPECT_TRUE(lifetime.expired());
    // 新的接受器可绑定同一端口，说明服务器已关闭监听；仅清理本测试创建的注册键。
    boost::asio::io_context context;
    boost::asio::ip::tcp::acceptor available(context,
        boost::asio::ip::tcp::endpoint(boost::asio::ip::address_v4::loopback(), static_cast<unsigned short>(port)));
    EXPECT_TRUE(available.is_open());
    const auto cleanup = registry.rm(registryKey);
    EXPECT_TRUE(cleanup.is_ok() || cleanup.error_code() == etcd::ERROR_KEY_NOT_FOUND);
}

}  // namespace
}  // namespace test
}  // namespace excelParserService
