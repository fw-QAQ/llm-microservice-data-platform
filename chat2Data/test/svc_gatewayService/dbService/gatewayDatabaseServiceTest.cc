#include <atomic>
#include <memory>
#include <string>
#include <thread>

#include <bite_scaffold/etcd.h>
#include <bite_scaffold/json_util.h>
#include <bite_scaffold/log.h>
#include <bite_scaffold/rpc.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>
#include <httplib.h>

#include "dbService.pb.h"
#include "errorHandler.h"
#include "gatewayServiceImpl.h"
#include "userService.pb.h"

namespace GatewayService {
namespace {

namespace db = chat2Data::DatabaseService;
namespace user = chat2Data::userService;

// 仅接受测试会话，故意让真实用户 ID 和网页提交的 userId 不同。
class TestUserService : public user::UserService {
public:
    /** @brief 为有效会话返回 owner，记录调用次数以检查请求校验顺序。 */
    void IsSessionValid(google::protobuf::RpcController*, const user::IsSessionValidRequest* request,
        user::IsSessionValidResponse* response, google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        ++_calls;
        response->set_is_valid(request->session_id() == "session");
        if (response->is_valid()) {
            response->set_user_id("owner");
        }
    }

    std::atomic<int> _calls{0};  // RPC 线程写入，HTTP 测试线程读取。
};

// 对每个数据库请求核对协议字段，用固定结果验证网关转换，无需外部数据库和文件存储。
class TestDatabaseService : public db::DatabaseService {
public:
    /** @brief 验证只向数据库服务传递一种配置，连接归属来自鉴权结果。 */
    void ConnectDatabase(google::protobuf::RpcController*, const db::ConnectDatabaseRequest* request,
        db::ConnectDatabaseResponse* response, google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        ++_calls;
        EXPECT_EQ(request->session_id(), "session");
        EXPECT_EQ(request->user_id(), "owner");
        const db::DatabaseConfig& config = request->database();
        if (request->request_id() == "mysql") {
            ASSERT_EQ(config.type(), db::DATABASE_TYPE_MYSQL);
            ASSERT_TRUE(config.has_mysql_config());
            const db::MySQLDatabaseConfig& mysql = config.mysql_config();
            EXPECT_EQ(mysql.host(), "host");
            EXPECT_EQ(mysql.port(), 3307);
            EXPECT_EQ(mysql.name(), "data");
            EXPECT_EQ(mysql.username(), "reader");
            EXPECT_EQ(mysql.password(), "test-password");
            EXPECT_EQ(mysql.charset(), "utf8mb4");
        } else {
            ASSERT_EQ(config.type(), db::DATABASE_TYPE_SQLITE);
            ASSERT_TRUE(config.has_sqlite_config());
            EXPECT_EQ(config.sqlite_config().file_id(), "business-id");
            EXPECT_EQ(config.sqlite_config().readonly(), request->request_id() == "readonly");
        }
        response->mutable_result()->set_connection_id("conn");
    }

    /** @brief 网页只断开指定连接，不能触发文件服务按文件 ID 清理的内部路径。 */
    void DisconnectDatabase(google::protobuf::RpcController*, const db::DisconnectDatabaseRequest* request,
        db::DisconnectDatabaseResponse*, google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        ++_calls;
        EXPECT_EQ(request->request_id(), "disconnect");
        EXPECT_EQ(request->session_id(), "session");
        EXPECT_EQ(request->connection_id(), "conn");
        EXPECT_TRUE(request->file_id().empty());
        EXPECT_TRUE(request->user_id().empty());
    }

    /** @brief 空库和真实数据库服务一样不创建 result，普通库返回两张表。 */
    void ListTables(google::protobuf::RpcController*, const db::ListTablesRequest* request,
        db::ListTablesResponse* response, google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        ++_calls;
        EXPECT_EQ(request->session_id(), "session");
        EXPECT_EQ(request->db_connect_id(), "conn+1");
        if (request->request_id() == "list") {
            response->mutable_result()->add_tables("商品");
            response->mutable_result()->add_tables("仓库");
        }
    }

    /** @brief 核对默认分页和强制查询原表两种请求，按请求 ID 返回空页或缺失结果。 */
    void GetTableData(google::protobuf::RpcController*, const db::GetTableDataRequest* request,
        db::GetTableDataResponse* response, google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        ++_calls;
        EXPECT_EQ(request->session_id(), "session");
        EXPECT_EQ(request->db_connect_id(), "conn");
        EXPECT_EQ(request->table_name(), "商品");
        if (request->request_id() == "missing") {
            return;
        }
        const bool original = request->request_id() == "original";
        EXPECT_EQ(request->force_original(), original);
        EXPECT_EQ(request->page_number(), original ? 2 : 1);
        EXPECT_EQ(request->page_size(), original ? 10 : 50);
        db::TableSchemaInfo* schema = response->mutable_result()->mutable_table_schema();
        db::ColumnInfo* column = schema->add_column_info();
        column->set_name("名称");
        column->set_type("TEXT");
        db::TableData* data = schema->mutable_table_data();
        data->set_current_page(request->page_number());
        data->set_page_size(request->page_size());
        data->set_total_rows(2);
        data->set_total_pages(1);
        if (!original) {
            data->add_rows()->add_cells("茶");
            data->add_rows()->add_cells("");
        }
    }

    /** @brief 返回副表状态或模拟后端失败，验证 HTTP 状态和业务错误码分开处理。 */
    void GetConnTempTables(google::protobuf::RpcController* controller, const db::GetConnTempTablesRequest* request,
        db::GetConnTempTablesResponse* response, google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        ++_calls;
        EXPECT_EQ(request->session_id(), "session");
        EXPECT_EQ(request->db_connect_id(), "excel_default");
        if (request->request_id() == "denied") {
            response->set_error_code(static_cast<int>(chat2Data::ErrorCode::DB_ACCESS_DENIED));
            response->set_error_msg("无权访问");
        } else if (request->request_id() == "offline") {
            controller->SetFailed("测试通信错误");
        } else if (request->request_id() == "modified") {
            response->add_temp_tables("商品_copy");
            response->set_has_temp_tables(true);
        }
    }

    std::atomic<int> _calls{0};  // 统计实际到达数据库服务的请求，包括失败请求。
};

// 通过本机 HTTP 和 brpc 验证完整路由，服务发现直接登记测试地址，不访问 Etcd。
class GatewayDatabaseTest : public testing::Test {
protected:
    /** @brief 启动两个测试 RPC 和真实网关，使用非默认服务名检查配置传递。 */
    void SetUp() override {
        bitelog::g_logger = spdlog::default_logger();
        ASSERT_EQ(_rpc.AddService(&_users, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(_rpc.AddService(&_database, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        brpc::ServerOptions options;
        options.num_threads = 4;
        ASSERT_EQ(_rpc.Start("127.0.0.1:0", &options), 0);
        _address = "127.0.0.1:" + std::to_string(_rpc.listen_address().port);
        _channels = std::make_shared<biterpc::SvcChannels>();
        for (const char* name : {"auth", "database"}) {
            _channels->setWatch(name);
            _channels->addNode(name, _address);
        }
        auto callback = [](std::string, std::string) {};
        const std::shared_ptr<bitesvc::SvcWatcher> watcher =
            std::make_shared<bitesvc::SvcWatcher>("http://127.0.0.1:1", callback, callback);
        _impl = std::make_unique<GatewayServiceImpl>(_channels, watcher, "auth", "file", "database");
        _impl->bindRoutes(_http);
        _http.new_task_queue = [] { return new httplib::ThreadPool(2); };
        const int port = _http.bind_to_any_port("127.0.0.1");
        ASSERT_GT(port, 0);
        _thread = std::thread([this] { _http.listen_after_bind(); });
        _http.wait_until_ready();
        _client = std::make_unique<httplib::Client>("127.0.0.1", port);
        _client->set_read_timeout(10, 0);
        _body["sessionId"] = "session";
        _body["userId"] = "forged";
    }

    /** @brief 等待 HTTP 请求退出后再关闭 RPC，避免回调访问已释放的测试服务。 */
    void TearDown() override {
        _http.stop();
        if (_thread.joinable()) {
            _thread.join();
        }
        _rpc.Stop(0);
        _rpc.Join();
    }

    /** @brief 发送当前请求并核对公共响应字段，表列表使用查询参数，其他接口发送 JSON。 */
    Json::Value send(const std::string& route, const std::string& id, int status = 200, int code = 0) {
        _body["requestId"] = id;
        std::string body;
        EXPECT_TRUE(bitejson::serialize(_body, &body));
        const std::string path = "/api/db/" + route;
        const httplib::Result result = route == "tables"
            ? _client->Get(path + "?requestId=" + id + "&sessionId=session&dbConnectId=conn%2B1")
            : _client->Post(path, body, "application/json");
        EXPECT_TRUE(result);
        Json::Value json;
        if (result) {
            EXPECT_EQ(result->status, status);
            std::string error;
            EXPECT_TRUE(bitejson::unserialize(result->body, &json, &error));
            EXPECT_EQ(json["requestId"].asString(), id);
            EXPECT_EQ(json["errorCode"].asInt(), code);
            if (code != 0) {
                EXPECT_FALSE(json.isMember("result"));
            }
        }
        return json;
    }

    TestUserService _users;  // 用户鉴权测试服务。
    TestDatabaseService _database;  // 数据库协议检查服务。
    brpc::Server _rpc;  // 两个 RPC 共用本机随机端口。
    std::string _address;  // 供注销测试节点使用。
    std::shared_ptr<biterpc::SvcChannels> _channels;  // 维护本机测试节点。
    std::unique_ptr<GatewayServiceImpl> _impl;  // HTTP 回调引用的接口实例。
    httplib::Server _http;  // 真实网关 HTTP 路由。
    std::thread _thread;  // 监听线程。
    std::unique_ptr<httplib::Client> _client;  // 通过回环地址请求网关。
    Json::Value _body{Json::objectValue};  // 当前用例的 POST 参数。
};

/** @brief 两种配置分别建连，网页断开只发送连接 ID，忽略伪造身份和内部清理字段。 */
TEST_F(GatewayDatabaseTest, ConnectAndDisconnect) {
    //1.验证 MySQL 参数和省略字符集时的默认值
    Json::Value& database = _body["database"];
    database["type"] = "MySQL";
    Json::Value& mysql = database["MySQL"];
    mysql["host"] = "host";
    mysql["port"] = 3307;
    mysql["name"] = "data";
    mysql["username"] = "reader";
    mysql["password"] = "test-password";
    EXPECT_EQ(send("connect", "mysql")["result"]["connectionId"].asString(), "conn");

    //2.使用业务文件 ID 分别请求默认读写和只读连接
    database.removeMember("MySQL");
    database["type"] = "SQLite";
    database["SQLite"]["fileId"] = "business-id";
    EXPECT_EQ(send("connect", "sqlite")["result"]["connectionId"].asString(), "conn");
    database["SQLite"]["readonly"] = true;
    EXPECT_EQ(send("connect", "readonly")["result"]["connectionId"].asString(), "conn");

    //3.断开请求不返回额外数据
    _body["fileId"] = "ignored";
    _body["connectionId"] = "conn";
    EXPECT_FALSE(send("disconnect", "disconnect").isMember("result"));
    EXPECT_EQ(_database._calls.load(), 4);
}

/** @brief 空库、空页和无修改状态都返回数组，分页的行数据可以直接按列下标读取。 */
TEST_F(GatewayDatabaseTest, TablesPagesAndStatus) {
    //1.检查查询参数解码后的表列表
    EXPECT_EQ(send("tables", "list")["result"]["tables"][1].asString(), "仓库");
    EXPECT_EQ(send("tables", "empty")["result"]["tables"], Json::Value(Json::arrayValue));

    //2.默认分页读修改结果，翻到原表第二页时保留表头和总行数
    _body["dbConnectId"] = "conn";
    _body["tableName"] = "商品";
    const Json::Value first = send("table/data", "first")["result"]["tableSchema"];
    EXPECT_EQ(first["tableName"].asString(), "商品");
    EXPECT_EQ(first["columnInfo"][0]["type"].asString(), "TEXT");
    ASSERT_EQ(first["tableData"]["rows"].size(), 2U);
    EXPECT_EQ(first["tableData"]["rows"][0][0].asString(), "茶");
    EXPECT_EQ(first["tableData"]["rows"][1][0].asString(), "");
    _body["forceOriginal"] = true;
    _body["pageNumber"] = 2;
    _body["pageSize"] = 10;
    const Json::Value second = send("table/data", "original")["result"]["tableSchema"];
    EXPECT_EQ(second["columnInfo"][0]["name"].asString(), "名称");
    EXPECT_EQ(second["tableData"]["rows"], Json::Value(Json::arrayValue));
    EXPECT_EQ(second["tableData"]["currentPage"].asInt(), 2);
    EXPECT_EQ(second["tableData"]["pageSize"].asInt(), 10);
    EXPECT_EQ(second["tableData"]["totalRows"].asInt(), 2);
    EXPECT_EQ(second["tableData"]["totalPages"].asInt(), 1);

    //3.状态响应中的修改标志和副表数组应同时更新
    _body["dbConnectId"] = "excel_default";
    const Json::Value changed = send("connection/status", "modified")["result"];
    EXPECT_TRUE(changed["hasModifications"].asBool());
    EXPECT_EQ(changed["tempTables"][0].asString(), "商品_copy");
    const Json::Value empty = send("connection/status", "clean")["result"];
    EXPECT_FALSE(empty["hasModifications"].asBool());
    EXPECT_EQ(empty["tempTables"], Json::Value(Json::arrayValue));
    EXPECT_EQ(_users._calls.load(), 6);
}

/** @brief 请求结构错误在鉴权之前返回，登录失效不能进入数据库服务。 */
TEST_F(GatewayDatabaseTest, InvalidRequestsStopBeforeDatabase) {
    //1.检查互斥配置、非法字段类型和重复的查询参数
    _body["database"]["type"] = "SQLite";
    _body["database"]["SQLite"]["fileId"] = "business-id";
    _body["database"]["MySQL"] = Json::Value(Json::objectValue);
    send("connect", "mixed", 400, 400);
    _body["database"].removeMember("MySQL");
    _body["database"]["SQLite"]["readonly"] = "true";
    send("connect", "bad-type", 400, 400);
    _body["dbConnectId"] = "conn";
    send("disconnect", "missing-id", 400, 400);
    _body["tableName"] = "商品";
    _body["pageSize"] = 1.5;
    send("table/data", "bad-size", 400, 400);
    _body["pageSize"] = 1;
    _body["forceOriginal"] = 1;
    send("table/data", "bad-flag", 400, 400);
    const httplib::Result duplicate =
        _client->Get("/api/db/tables?requestId=test&sessionId=a&sessionId=b&dbConnectId=conn");
    ASSERT_TRUE(duplicate);
    EXPECT_EQ(duplicate->status, 400);
    EXPECT_EQ(_users._calls.load(), 0);

    //2.有效的请求结构仍需校验登录会话
    _body["sessionId"] = "expired";
    send("connection/status", "expired", 401, static_cast<int>(chat2Data::ErrorCode::USER_SESSION_INVALID));
    EXPECT_EQ(_database._calls.load(), 0);
}

/** @brief 后端业务错误原样返回，成功响应缺字段和服务不可用分别报告 500 和 503。 */
TEST_F(GatewayDatabaseTest, DistinguishesBackendErrors) {
    //1.缺失分页数据不能当成空页返回
    _body["dbConnectId"] = "conn";
    _body["tableName"] = "商品";
    send("table/data", "missing", 500, 500);

    //2.区分权限错误、通信故障和节点下线
    _body["dbConnectId"] = "excel_default";
    const int denied = static_cast<int>(chat2Data::ErrorCode::DB_ACCESS_DENIED);
    EXPECT_EQ(send("connection/status", "denied", 200, denied)["errorMsg"].asString(), "无权访问");
    send("connection/status", "offline", 503, 503);
    _channels->delNode("database", _address);
    send("connection/status", "removed", 503, 503);
    EXPECT_EQ(_database._calls.load(), 3);
}

}  // namespace
}  // namespace GatewayService
