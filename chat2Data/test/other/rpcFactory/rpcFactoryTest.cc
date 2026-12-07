#include <atomic>
#include <memory>
#include <stdexcept>
#include <utility>

#include <bite_scaffold/log.h>
#include <bite_scaffold/rpc.h>
#include <boost/asio.hpp>
#include <google/protobuf/descriptor.pb.h>
#include <gtest/gtest.h>

#include "excelParseService.pb.h"

namespace chat2Data {
namespace test {
namespace {

class TrackedService : public excelParseService::ExcelParserService {
public:
    explicit TrackedService(std::shared_ptr<std::atomic<int>> destructions, bool empty = false)
        : _destructions(std::move(destructions)), _empty(empty) {
        if (_empty) {
            google::protobuf::FileDescriptorProto file;
            file.set_name("rpcFactoryEmpty.proto");
            file.set_package("rpcFactoryTest");
            file.add_service()->set_name("EmptyService");
            if (!_pool.BuildFile(file)) {
                throw std::runtime_error("创建空 RPC 测试描述失败");
            }
        }
    }

    ~TrackedService() override { ++(*_destructions); }

    const google::protobuf::ServiceDescriptor* GetDescriptor() override {
        // 描述由对象内部的池持有；无方法的服务会被 brpc 在接管接口前拒绝。
        return _empty ? _pool.FindServiceByName("rpcFactoryTest.EmptyService")
            : excelParseService::ExcelParserService::GetDescriptor();
    }

private:
    std::shared_ptr<std::atomic<int>> _destructions;  // 接口析构次数，跨工厂调用保留以检查唯一释放。
    bool _empty;  // 是否用无 RPC 方法的描述触发 AddService 失败。
    google::protobuf::DescriptorPool _pool;  // 空服务描述及其生命周期，仅用于绑定失败测试。
};

class RpcFactoryTest : public testing::Test {
protected:
    void SetUp() override {
        static const bool INITIALIZED = [] {
            bitelog::log_settings settings;
            settings.level = spdlog::level::warn;
            bitelog::bitelog_init(settings);
            return true;
        }();
        (void)INITIALIZED;
    }
};

TEST_F(RpcFactoryTest, RejectsNullService) {
    EXPECT_FALSE(biterpc::RpcServerFactory::create(0, nullptr));
}

TEST_F(RpcFactoryTest, ReclaimsServiceWhenBindingFailsBeforeOwnershipTransfer) {
    auto destructions = std::make_shared<std::atomic<int>>(0);
    EXPECT_FALSE(biterpc::RpcServerFactory::create(0, new TrackedService(destructions, true)));
    EXPECT_EQ(destructions->load(), 1);
}

TEST_F(RpcFactoryTest, ReclaimsServiceWhenListeningFailsAfterOwnershipTransfer) {
    boost::asio::io_context context;
    boost::asio::ip::tcp::acceptor occupied(context,
        boost::asio::ip::tcp::endpoint(boost::asio::ip::address_v4::loopback(), 0));
    auto destructions = std::make_shared<std::atomic<int>>(0);
    EXPECT_FALSE(biterpc::RpcServerFactory::create(
        occupied.local_endpoint().port(), new TrackedService(destructions)));
    EXPECT_EQ(destructions->load(), 1);
}

TEST_F(RpcFactoryTest, StartsServerAndAliasSharesOwnershipWithoutDeletingServiceTwice) {
    auto destructions = std::make_shared<std::atomic<int>>(0);
    {
        auto* service = new TrackedService(destructions);
        auto server = biterpc::RpcServerFactory::create(0, service);
        ASSERT_TRUE(server);
        EXPECT_EQ(server->status(), brpc::Server::RUNNING);
        EXPECT_GT(server->listen_address().port, 0);
        EXPECT_FALSE(server->options().has_builtin_services);
        EXPECT_EQ(server->options().num_threads, 0);
        auto serviceAlias = std::shared_ptr<TrackedService>(server, service);
        server->Stop(0);
        server->Join();
        server.reset();
        EXPECT_EQ(destructions->load(), 0);
        EXPECT_NE(serviceAlias.get(), nullptr);
    }
    EXPECT_EQ(destructions->load(), 1);
}

}  // namespace
}  // namespace test
}  // namespace chat2Data
