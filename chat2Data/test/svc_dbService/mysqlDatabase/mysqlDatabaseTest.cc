#include <cstdlib>
#include <memory>

#include <gtest/gtest.h>

#include "mysqlDatabase.h"
#include "testSupport.h"
#include "utils.h"

namespace databaseService {
namespace test {
namespace {

// 真实 MySQL 集成测试夹具，从环境读取连接配置，每个用例创建独有表，结束时仅清理本用例登记的表。
class MySQLDatabaseTest : public testing::Test {
protected:
    /** @brief 检查后端配置并创建独立测试表；缺少主机、用户或数据库变量时跳过，不尝试猜测连接凭据。 */
    void SetUp() override {
        //1.真实后端参数必须由测试环境提供，缺少必要变量时明确标记跳过，不计作集成验证通过
        const char* host = std::getenv("CHAT2DATA_MYSQL_HOST");
        const char* user = std::getenv("CHAT2DATA_MYSQL_USER");
        const char* database = std::getenv("CHAT2DATA_MYSQL_DATABASE");
        if (!host || !user || !database) {
            GTEST_SKIP() << "Set CHAT2DATA_MYSQL_HOST, CHAT2DATA_MYSQL_USER and CHAT2DATA_MYSQL_DATABASE";
        }

        //2.读取可选密码、端口和套接字路径后建立连接，源码与日志中均不写出实际密码。
        MySQLConfig config;
        config._host = host;
        config._user = user;
        config._database = database;
        const char* password = std::getenv("CHAT2DATA_MYSQL_PASSWORD");
        const char* port = std::getenv("CHAT2DATA_MYSQL_PORT");
        const char* socket = std::getenv("CHAT2DATA_MYSQL_SOCKET");
        if (password) config._password = password;
        if (port) config._port = static_cast<unsigned int>(std::stoul(port));
        if (socket) config._options["unixSocket"] = socket;
        _database.reset(new MySQLDatabase(config));
        _database->connect();

        //3.生成唯一表名并先登记清理范围，再建支持事务的 InnoDB 表，建表响应不明确时也可尝试清理。
        _table = _database->quoteIdentifier("driver_test_" + chat2Data::Utils::uuid());
        _tablesToDrop.push_back(_table);
        _database->executeUpdate("CREATE TABLE " + _table
            + " (id BIGINT PRIMARY KEY, value LONGTEXT, score DOUBLE, flag BOOLEAN,"
              " amount DECIMAL(30,10)) ENGINE=InnoDB;");
    }

    /** @brief 尽量恢复连接、回滚并删除当前用例登记的表；清理失败记录测试失败，避免悄悄遗留测试数据。 */
    void TearDown() override {
        //1.没有登记表名说明用例未进入建表阶段，例如缺配置被跳过，无需访问后端
        if (_tablesToDrop.empty()) return;
        try {

            //2.必要时重新连接并回滚，只删除登记的唯一表名，不扩大清理范围。
            if (!_database->isConnected()) _database->connect();
            _database->rollback();
            for (const auto& table : _tablesToDrop) {
                _database->executeUpdate("DROP TABLE IF EXISTS " + table + ";");
            }
        } catch (const chat2Data::Chat2DataException& error) {

            //3.清理错误也属于本用例失败，使用 ADD_FAILURE 记录，而不是吞掉异常后报告通过。
            ADD_FAILURE() << "Test table cleanup failed: " << error.what();
        }
    }

    std::unique_ptr<MySQLDatabase> _database;  // 独占真实连接，凭据只来自测试环境。
    std::string _table;  // 本用例唯一表名，清理范围仅限此表。
    std::vector<std::string> _tablesToDrop;  // 仅登记本用例生成的唯一名称，建表响应不明确时也可清理。
};

/** @brief 检查预编译写入及两种查询路径，预期长文本、空字符、NULL 和布尔值正确往返，DECIMAL 精度保留。 */
TEST_F(MySQLDatabaseTest, PreparedBindingReadsLongNullEmptyAndBooleanValues) {
    //1.准备超过初始接收缓冲区的文本，并混入中文、空字符和类似 SQL 的文字，全部作为参数数据写入
    const std::string longValue = std::string(30000, 'x') + std::string("\0中文;--", 10);
    _database->executePreparedUpdate("INSERT INTO " + _table + " VALUES (?, ?, ?, ?, ?);",
                                     {1, longValue, 2.5, true, "1.1234567890"});
    _database->executePreparedUpdate("INSERT INTO " + _table + " VALUES (?, ?, ?, ?, ?);",
                                     {2, "", nullptr, false, nullptr});
    _database->executePreparedUpdate("INSERT INTO " + _table + " VALUES (?, ?, ?, ?, ?);",
                                     {3, "x'); DROP TABLE original; --", nullptr, nullptr, nullptr});

    //2.分别用普通查询和预编译查询读取相同记录，后者同时覆盖长字段扩容补读，核对两条路径的数据一致。
    for (const bool prepared : {false, true}) {
        const std::string sql = "SELECT * FROM " + _table + " ORDER BY id;";
        const auto result = prepared ? _database->executePreparedQuery(sql, {}) : _database->executeQuery(sql);
        ASSERT_EQ(result.getRowCount(), 3U);
        EXPECT_EQ(result.getRow(0)[1].asString(), longValue);
        EXPECT_DOUBLE_EQ(result.getRow(0)[2].asDouble(), 2.5);
        EXPECT_EQ(result.getRow(0)[3].asInt(), 1);
        EXPECT_EQ(result.getRow(0)[4].asString(), "1.1234567890");

        //3.空串与 NULL 必须区分，false 的值不能被相邻 NULL 标记覆盖。
        EXPECT_FALSE(result.getRow(1)[1].isNull());
        EXPECT_EQ(result.getRow(1)[1].asString(), "");
        EXPECT_TRUE(result.getRow(1)[2].isNull());
        EXPECT_EQ(result.getRow(1)[3].asInt(), 0);
        EXPECT_TRUE(result.getRow(2)[3].isNull());
    }
}

/** @brief 检查事务和结构操作边界，预期拒绝嵌套及事务内删表，回滚清除记录，提交保留记录且不允许重复提交。 */
TEST_F(MySQLDatabaseTest, TransactionRollbackCommitAndDdlBoundary) {
    //1.开启事务并写入，重复开启和可能隐式提交的 DROP TABLE 必须被驱动提前拒绝
    _database->beginTransaction();
    _database->executePreparedUpdate("INSERT INTO " + _table + "(id) VALUES (?);", {1});
    expectError([&] { _database->beginTransaction(); }, chat2Data::ErrorCode::DB_TRANSACTION_ERROR);
    expectError([&] { _database->executeUpdate("DROP TABLE " + _table + ";"); },
                chat2Data::ErrorCode::DB_TRANSACTION_ERROR);

    //2.连续回滚两次，检查未提交记录已消失，异常清理允许重复调用。
    _database->rollback();
    _database->rollback();
    EXPECT_EQ(_database->executeQuery("SELECT * FROM " + _table + ";").getRowCount(), 0U);

    //3.在新事务写入另一条记录并提交，预期记录保留，第二次提交因已无事务而报错。
    _database->beginTransaction();
    _database->executeUpdate("INSERT INTO " + _table + "(id) VALUES (2);");
    _database->commit();
    expectError([&] { _database->commit(); }, chat2Data::ErrorCode::DB_TRANSACTION_ERROR);
    EXPECT_EQ(_database->executeQuery("SELECT * FROM " + _table + ";").getRowCount(), 1U);
}

/** @brief 重复触发 MySQL 执行、绑定和预编译错误，预期错误类别正确，失败后连接仍能查询原记录。 */
TEST_F(MySQLDatabaseTest, ErrorsReleaseResourcesAndLeaveConnectionUsable) {
    //1.写入已占用的主键，再多次制造重复主键、缺少参数和列不存在错误，覆盖各阶段的异常清理
    _database->executeUpdate("INSERT INTO " + _table + "(id) VALUES (1);");
    for (int iteration = 0; iteration < 20; ++iteration) {
        expectError([&] { _database->executePreparedUpdate("INSERT INTO " + _table + "(id) VALUES (?);", {1}); },
                    chat2Data::ErrorCode::DB_QUERY_ERROR);
        expectError([&] { _database->executePreparedQuery("SELECT ?;", {}); },
                    chat2Data::ErrorCode::DB_BIND_ERROR);
        expectError([&] { _database->executePreparedQuery("SELECT missing_column FROM " + _table + ";", {}); },
                    chat2Data::ErrorCode::DB_PREPARE_ERROR);
    }

    //2.删除数据库应在本地校验阶段拒绝；随后探测并查询，确认连接和原表数据仍可使用。
    expectError([&] { _database->executeUpdate("DROP DATABASE forbidden;"); }, chat2Data::ErrorCode::DB_DANGEROUS_SQL);
    EXPECT_TRUE(_database->testConnection());
    EXPECT_EQ(_database->executeQuery("SELECT COUNT(*) FROM " + _table + ";").getRow(0)[0].asInt(), 1);
}

/** @brief 检查零行列信息、表结构查询和大无符号数，预期空结果有表头，超出有符号范围的值以字符串返回。 */
TEST_F(MySQLDatabaseTest, MetadataEmptyResultsAndLargeUnsignedValues) {
    //1.零行 SELECT 保留列名，DESC 返回表结构，二者都走查询入口
    const auto empty = _database->executeQuery("SELECT id, value FROM " + _table + " WHERE id=99;");
    EXPECT_EQ(empty.getRowCount(), 0U);
    EXPECT_EQ(empty._columnNames, std::vector<std::string>({"id", "value"}));
    EXPECT_GT(_database->executeQuery("DESC " + _table + ";").getRowCount(), 0U);

    //2.用无符号 64 位最大值检查溢出保护，不能截断成负数或丢失精度，应原样保存十进制文本。
    const auto result = _database->executePreparedQuery("SELECT CAST(18446744073709551615 AS UNSIGNED);", {});
    ASSERT_EQ(result.getRowCount(), 1U);
    EXPECT_EQ(result.getRow(0)[0].getType(), ParamType::STRING);
    EXPECT_EQ(result.getRow(0)[0].asString(), "18446744073709551615");

    //3.MySQL 的单个合法名称使用反引号引用，保留中文和连接符。
    EXPECT_EQ(_database->quoteIdentifier("中文-列"), "`中文-列`");
}

/** @brief 检查副本表可以独立删除记录和清空，预期副本行数变化不影响原表，新增副本也登记到清理列表。 */
TEST_F(MySQLDatabaseTest, CopyCanBeModifiedAndDroppedWithoutChangingOriginal) {
    //1.在原测试表写入两行，为副本生成另一唯一名称，并在创建前登记清理责任
    _database->executeUpdate("INSERT INTO " + _table + "(id) VALUES (1), (2);");
    const std::string copy = _database->quoteIdentifier("driver_copy_" + chat2Data::Utils::uuid());
    _tablesToDrop.push_back(copy);

    //2.CREATE TABLE LIKE 只复制结构，随后 INSERT SELECT 复制数据，确保副本真实包含独立的记录。
    _database->executeUpdate("CREATE TABLE " + copy + " LIKE " + _table + ";");
    _database->executeUpdate("INSERT INTO " + copy + " SELECT * FROM " + _table + ";");

    //3.删除副本中的一行再清空副本，最终原表应仍有两行，用例结束由夹具删除原表和副本。
    EXPECT_EQ(_database->executeUpdate("DELETE FROM " + copy + " WHERE id=1;")._affectedRows, 1U);
    EXPECT_EQ(_database->executeQuery("SELECT COUNT(*) FROM " + copy + ";").getRow(0)[0].asInt(), 1);
    _database->executeUpdate("TRUNCATE TABLE " + copy + ";");
    EXPECT_EQ(_database->executeQuery("SELECT COUNT(*) FROM " + _table + ";").getRow(0)[0].asInt(), 2);
}

/** @brief 尝试连接本地测试端口并预期失败，检查部分初始化的连接已清理，状态不可用且重复关闭不出错。 */
TEST(MySQLConnectionTest, FailedConnectClosesPartialHandleAndReportsFailure) {
    //1.使用本地 1 号端口和 1 秒连接超时制造连接失败，此用例不依赖真实 MySQL 测试环境变量
    MySQLConfig config;
    config._host = "127.0.0.1";
    config._port = 1;
    config._user = "test";
    config._database = "test_db";
    config._connectTimeoutSeconds = 1;
    MySQLDatabase database(config);

    //2.确认失败被转换为项目连接错误，没有把已分配但未连通的句柄标记为可用，再验证重复关闭。
    expectError([&] { database.connect(); }, chat2Data::ErrorCode::DB_CONNECTION_ERROR);
    EXPECT_FALSE(database.isConnected());
    EXPECT_FALSE(database.testConnection());
    database.disconnect();
    database.disconnect();
}

}  // namespace
}  // namespace test
}  // namespace databaseService
