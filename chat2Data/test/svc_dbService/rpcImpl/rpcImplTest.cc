#include <bite_scaffold/rpc.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>

#include "dbServiceImpl.h"
#include "fileService.pb.h"
#include "serviceTestSupport.h"
#include "userService.pb.h"

namespace databaseService {
namespace test {
namespace {

// 仅验证登录会话传递的本机依赖，不访问 MySQL 或 Redis。
class TestUserService : public chat2Data::userService::UserService {
public:
    /** @brief valid-session 对应 alice，其他会话无效；总是完成回调。 */
    void IsSessionValid(google::protobuf::RpcController*,
        const chat2Data::userService::IsSessionValidRequest* request,
        chat2Data::userService::IsSessionValidResponse* response, google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        response->set_request_id(request->request_id());
        if (request->session_id() == "backend-error") {
            response->set_error_code(static_cast<int>(chat2Data::ErrorCode::USER_MYSQL_ERROR));
            return;
        }
        response->set_is_valid(request->session_id() == "valid-session");
        if (response->is_valid()) {
            response->set_user_id("alice");
        }
    }
};

// 返回文件不存在，验证业务 ID 和真实会话被传递到文件服务，而不触发 FastDFS 下载。
class TestFileService : public chat2Data::fileService::FileService {
public:
    /** @brief 接收预期文件 ID 和会话时返回 FILE_NOT_FOUND，否则返回 FILE_ACCESS_DENIED。 */
    void GetSQLiteFile(google::protobuf::RpcController*,
        const chat2Data::fileService::GetSQLiteFileRequest* request,
        chat2Data::fileService::GetSQLiteFileResponse* response, google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        response->set_request_id(request->request_id());
        response->set_error_code(static_cast<int>(request->file_id() == "business-file"
            && request->session_id() == "valid-session" ? chat2Data::ErrorCode::FILE_NOT_FOUND
                                                      : chat2Data::ErrorCode::FILE_ACCESS_DENIED));
    }
};

// 使用真实 brpc 监听和 SQLite 驱动验证完整的协议传输，不模拟业务方法。
class RpcTest : public BusinessTest {
protected:
    /** @brief 启动数据库、用户和文件测试服务，客户端重试关闭，避免测试重复写入。 */
    void SetUp() override {
        BusinessTest::SetUp();
        std::unique_ptr<DBServiceImpl> service = std::make_unique<DBServiceImpl>(_business);
        _server = biterpc::RpcServerFactory::create(0, service.release());
        ASSERT_TRUE(_server);
        brpc::ChannelOptions options;
        options.timeout_ms = 5000;
        options.max_retry = 0;
        ASSERT_EQ(_channel.Init(("127.0.0.1:" + std::to_string(_server->listen_address().port)).c_str(), &options), 0);
        std::unique_ptr<TestUserService> user = std::make_unique<TestUserService>();
        _userServer = biterpc::RpcServerFactory::create(0, user.release());
        ASSERT_TRUE(_userServer);
        _channels->setWatch("userService");
        _channels->addNode("userService", "127.0.0.1:" + std::to_string(_userServer->listen_address().port));
        std::unique_ptr<TestFileService> file = std::make_unique<TestFileService>();
        _fileServer = biterpc::RpcServerFactory::create(0, file.release());
        ASSERT_TRUE(_fileServer);
        _channels->setWatch("FileService");
        _channels->addNode("FileService", "127.0.0.1:" + std::to_string(_fileServer->listen_address().port));
    }
    /** @brief 先停止 RPC 并等待请求完成，再由基类清理内存数据库，避免业务引用提前销毁。 */
    void TearDown() override {
        for (const std::shared_ptr<brpc::Server>& server : {_server, _userServer, _fileServer}) {
            if (server) {
                server->Stop(0);
                server->Join();
            }
        }
        _server.reset();
        _userServer.reset();
        _fileServer.reset();
        BusinessTest::TearDown();
    }
    std::shared_ptr<brpc::Server> _server;  // 数据库 RPC。
    std::shared_ptr<brpc::Server> _userServer;  // 会话依赖 RPC。
    std::shared_ptr<brpc::Server> _fileServer;  // 文件依赖 RPC。
    brpc::Channel _channel;  // 对本机数据库 RPC 的真实连接。
};

/** @brief 验证列表、结构、采样和修改结果，分页可切换原表与副表，SQL 查询保持原值。 */
TEST_F(RpcTest, QueryAndModificationResponsesMatchProtocol) {
    chat2Data::DatabaseService::DatabaseService_Stub stub(&_channel);
    //1.表列表和分页响应完整，并回显请求 ID
    chat2Data::DatabaseService::ListTablesRequest list;
    list.set_request_id("list-request");
    list.set_db_connect_id(_connectionId);
    list.set_session_id("valid-session");
    chat2Data::DatabaseService::ListTablesResponse tables;
    brpc::Controller listController;
    stub.ListTables(&listController, &list, &tables, nullptr);
    ASSERT_FALSE(listController.Failed());
    ASSERT_EQ(tables.error_code(), 0);
    EXPECT_EQ(tables.request_id(), "list-request");
    ASSERT_EQ(tables.result().tables_size(), 1);
    EXPECT_EQ(tables.result().tables(0), "商品");
    chat2Data::DatabaseService::GetTableDataRequest page;
    page.set_db_connect_id(_connectionId);
    page.set_session_id("valid-session");
    page.set_table_name("商品");
    page.set_page_size(1);
    page.set_page_number(2);
    chat2Data::DatabaseService::GetTableDataResponse data;
    brpc::Controller pageController;
    stub.GetTableData(&pageController, &page, &data, nullptr);
    ASSERT_EQ(data.error_code(), 0);
    EXPECT_EQ(data.result().table_schema().column_info_size(), 3);
    EXPECT_EQ(data.result().table_schema().table_data().total_rows(), 2);
    ASSERT_EQ(data.result().table_schema().table_data().rows_size(), 1);
    EXPECT_EQ(data.result().table_schema().table_data().rows(0).cells(2), "");

    //2.结构与采样接口提供模型上下文
    chat2Data::DatabaseService::GetTableStructRequest structure;
    structure.set_db_connect_id(_connectionId);
    structure.set_table_name("商品");
    chat2Data::DatabaseService::GetTableStructResponse schema;
    brpc::Controller schemaController;
    stub.GetTableStruct(&schemaController, &structure, &schema, nullptr);
    ASSERT_EQ(schema.error_code(), 0);
    EXPECT_NE(schema.table_struct().find("PRIMARY KEY"), std::string::npos);
    chat2Data::DatabaseService::GetSampleDataRequest sample;
    sample.set_db_connect_id(_connectionId);
    sample.set_table_name("商品");
    chat2Data::DatabaseService::GetSampleDataResponse samples;
    brpc::Controller sampleController;
    stub.GetSampleData(&sampleController, &sample, &samples, nullptr);
    EXPECT_EQ(samples.error_code(), 0);
    EXPECT_NE(samples.sample_data().find("null"), std::string::npos);

    //3.修改响应和临时表状态匹配，随后查询原表仍为原值
    chat2Data::DatabaseService::ExecuteSQLRequest execute;
    execute.set_db_connect_id(_connectionId);
    execute.set_session_id("valid-session");
    execute.set_sql("UPDATE 商品 SET 价格 = 5;");
    chat2Data::DatabaseService::ExecuteSQLResponse execution;
    brpc::Controller executeController;
    stub.ExecuteSQL(&executeController, &execute, &execution, nullptr);
    ASSERT_EQ(execution.error_code(), 0);
    EXPECT_FALSE(execution.is_query());
    EXPECT_EQ(execution.affected_rows(), 2);
    chat2Data::DatabaseService::GetConnTempTablesRequest temporary;
    temporary.set_db_connect_id(_connectionId);
    chat2Data::DatabaseService::GetConnTempTablesResponse copies;
    brpc::Controller copiesController;
    stub.GetConnTempTables(&copiesController, &temporary, &copies, nullptr);
    EXPECT_EQ(copies.error_code(), 0);
    EXPECT_TRUE(copies.has_temp_tables());
    EXPECT_EQ(copies.temp_tables_size(), 1);

    //4.仍传原表名，省略 force_original 时优先显示修改后的价格
    brpc::Controller modifiedController;
    stub.GetTableData(&modifiedController, &page, &data, nullptr);
    ASSERT_FALSE(modifiedController.Failed());
    ASSERT_EQ(data.error_code(), 0);
    ASSERT_EQ(data.result().table_schema().table_data().rows_size(), 1);
    EXPECT_EQ(data.result().table_schema().table_data().rows(0).cells(1), "5");

    //5.强制查原表后第二页仍为 200，直接执行 SQL 也应读到原始价格
    page.set_force_original(true);
    brpc::Controller originalController;
    stub.GetTableData(&originalController, &page, &data, nullptr);
    ASSERT_FALSE(originalController.Failed());
    ASSERT_EQ(data.error_code(), 0);
    ASSERT_EQ(data.result().table_schema().table_data().rows_size(), 1);
    EXPECT_EQ(data.result().table_schema().table_data().rows(0).cells(1), "200");
    execute.set_sql("SELECT 价格 FROM 商品 ORDER BY id;");
    brpc::Controller queryController;
    stub.ExecuteSQL(&queryController, &execute, &execution, nullptr);
    EXPECT_EQ(execution.error_code(), 0);
    EXPECT_TRUE(execution.is_query());
    EXPECT_EQ(execution.rows(0).cells(0), "100");
}

/** @brief 导入空工作表、部分删除、断开及退出清理 RPC 均调用真实业务并返回规定结果。 */
TEST_F(RpcTest, ImportDropDisconnectAndLogoutUseBusinessLifecycle) {
    chat2Data::DatabaseService::DatabaseService_Stub stub(&_channel);
    //1.零数据行的工作表仍创建结构和系统主键
    chat2Data::DatabaseService::ImportExcelDataRequest import;
    import.set_db_connect_id(_connectionId);
    import.set_table_name("空工作表");
    import.mutable_worksheet_data()->set_total_cols(1);
    import.mutable_worksheet_data()->add_columns()->set_name("名称");
    import.mutable_worksheet_data()->mutable_columns(0)->set_type("TEXT");
    chat2Data::DatabaseService::ImportExcelDataResponse imported;
    brpc::Controller importController;
    stub.ImportExcelData(&importController, &import, &imported, nullptr);
    ASSERT_EQ(imported.error_code(), 0);
    EXPECT_EQ(imported.result().imported_rows(), 0);
    EXPECT_EQ(imported.result().table_name(), "空工作表");

    //2.部分失败保留删除成功列表，不能被统一异常转换清空
    chat2Data::DatabaseService::DropTableExcelRequest drop;
    drop.set_request_id("partial-drop");
    drop.set_db_connect_id(_connectionId);
    drop.add_table_names("空工作表");
    drop.add_table_names("非法;名称");
    chat2Data::DatabaseService::DropTableExcelResponse dropped;
    brpc::Controller dropController;
    stub.DropTableExcel(&dropController, &drop, &dropped, nullptr);
    EXPECT_EQ(dropped.error_code(), static_cast<int>(chat2Data::ErrorCode::DB_CLEANUP_ERROR));
    EXPECT_EQ(dropped.request_id(), "partial-drop");
    EXPECT_EQ(dropped.result().dropped_count(), 1);
    EXPECT_EQ(dropped.result().failed_tables_size(), 1);

    //3.按用户清理连接后重复断开视为已完成
    chat2Data::DatabaseService::DeleteUserAllConnRequest logout;
    logout.set_user_id("alice");
    chat2Data::DatabaseService::DeleteUserAllConnResponse loggedOut;
    brpc::Controller logoutController;
    stub.DeleteUserAllConn(&logoutController, &logout, &loggedOut, nullptr);
    EXPECT_EQ(loggedOut.error_code(), 0);
    EXPECT_FALSE(_manager->getConnection(_connectionId));
    chat2Data::DatabaseService::DisconnectDatabaseRequest disconnect;
    disconnect.set_connection_id(_connectionId);
    chat2Data::DatabaseService::DisconnectDatabaseResponse disconnected;
    brpc::Controller disconnectController;
    stub.DisconnectDatabase(&disconnectController, &disconnect, &disconnected, nullptr);
    EXPECT_EQ(disconnected.error_code(), 0);
}

/** @brief 无效会话、连接配置和依赖返回故障分别转换为项目错误，真实会话传递给文件服务。 */
TEST_F(RpcTest, AuthenticationConfigurationAndDependencyFailuresStayExplicit) {
    chat2Data::DatabaseService::DatabaseService_Stub stub(&_channel);
    //1.无效会话不执行查询，响应不会残留上次的结果
    chat2Data::DatabaseService::ListTablesRequest list;
    list.set_request_id("invalid-session");
    list.set_session_id("invalid");
    list.set_db_connect_id(_connectionId);
    chat2Data::DatabaseService::ListTablesResponse tables;
    tables.mutable_result()->add_tables("过期结果");
    brpc::Controller listController;
    stub.ListTables(&listController, &list, &tables, nullptr);
    EXPECT_EQ(tables.error_code(), static_cast<int>(chat2Data::ErrorCode::DB_SESSION_INVALID));
    EXPECT_FALSE(tables.has_result());
    EXPECT_EQ(tables.request_id(), "invalid-session");
    list.set_session_id("backend-error");
    brpc::Controller backendController;
    stub.ListTables(&backendController, &list, &tables, nullptr);
    EXPECT_EQ(tables.error_code(), static_cast<int>(chat2Data::ErrorCode::USER_MYSQL_ERROR));

    //2.缺失 MySQL 配置在工厂构造阶段失败，不连接外部服务器
    chat2Data::DatabaseService::ConnectDatabaseRequest connect;
    connect.set_session_id("valid-session");
    connect.set_user_id("alice");
    connect.mutable_database()->set_type(chat2Data::DatabaseService::DATABASE_TYPE_MYSQL);
    connect.mutable_database()->mutable_mysql_config();
    chat2Data::DatabaseService::ConnectDatabaseResponse connected;
    brpc::Controller mysqlController;
    stub.ConnectDatabase(&mysqlController, &connect, &connected, nullptr);
    EXPECT_EQ(connected.error_code(), static_cast<int>(chat2Data::ErrorCode::DB_INVALID_ARGUMENT));

    //3.SQLite 传业务文件 ID 和真实会话，文件服务拒绝后不触发 SDK 下载
    connect.mutable_database()->set_type(chat2Data::DatabaseService::DATABASE_TYPE_SQLITE);
    connect.mutable_database()->mutable_sqlite_config()->set_file_id("business-file");
    brpc::Controller sqliteController;
    stub.ConnectDatabase(&sqliteController, &connect, &connected, nullptr);
    EXPECT_EQ(connected.error_code(), static_cast<int>(chat2Data::ErrorCode::FILE_NOT_FOUND));
}

}  // namespace
}  // namespace test
}  // namespace databaseService
