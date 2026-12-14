#include "dbServer.h"
#include "dbServerBuilder.h"
#include "serviceTestSupport.h"

namespace databaseService {
namespace test {
namespace {

/** @brief 未构建的服务没有监听端口，启动明确报错，多次停止安全。 */
TEST(DBServerTest, UnbuiltServerReportsStateAndStopsRepeatedly) {
    //1.默认对象不等同于正在运行的正式服务
    DBServer server;
    EXPECT_FALSE(server.isRunning());
    EXPECT_EQ(server.getPort(), 0);
    expectError([&] { server.start(); }, chat2Data::ErrorCode::DB_SERVER_NOT_RUNNING);
    //2.没有任何组件时停止和析构均安全
    EXPECT_NO_THROW(server.stop());
    EXPECT_NO_THROW(server.stop());
}

/** @brief 端口无效在初始化 SDK 或连接前失败，不留下监听或后台清理线程。 */
TEST(DBServerBuilderTest, InvalidPortFailsBeforeStartingComponents) {
    DBServerBuilder builder;
    builder.setPort(-1);
    expectError([&] { builder.build(); }, chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    builder.setPort(65536);
    expectError([&] { builder.build(); }, chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
}

/** @brief 默认连接的非法配置交由驱动检查，失败后连接索引保持为空。 */
TEST(DBServerBuilderTest, DefaultConnectionFailureDoesNotRegisterPartialConnection) {
    const std::shared_ptr<DBConnMgr> manager = std::make_shared<DBConnMgr>();
    const std::shared_ptr<DBBusiness> business = std::make_shared<DBBusiness>(manager,
        std::make_shared<biterpc::SvcChannels>(), MySQLConfig());
    //1.空账号和数据库配置在驱动构造阶段失败，不访问外部后端
    expectError([&] { business->initializeDefaultConnection(); }, chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    //2.默认连接不能提前登记成已成功，失败对象仍能正常清理
    EXPECT_FALSE(manager->getConnection(EXCEL_DEFAULT_CONN_ID));
    EXPECT_TRUE(manager->getUserConnections().empty());
}

}  // namespace
}  // namespace test
}  // namespace databaseService
