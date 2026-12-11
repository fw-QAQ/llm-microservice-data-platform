#include <filesystem>
#include <fstream>
#include <memory>

#include <gtest/gtest.h>

#include "sqliteDatabase.h"
#include "testSupport.h"
#include "utils.h"

namespace databaseService {
namespace test {
namespace {

// 为文件数据库用例生成唯一临时路径，数据库对象先销毁，再清理对应文件，不触碰其他用例的数据。
class TemporaryDatabaseFile {
public:
    /** @brief 组织临时目录中的唯一 .db 路径，实际文件由后续连接或文件写入操作创建。 */
    TemporaryDatabaseFile() {
        _config._filePath = (std::filesystem::temp_directory_path() / (chat2Data::Utils::uuid() + ".db")).string();
    }
    /** @brief 清理当前用例的临时文件，通过 error_code 接收失败状态，避免析构时抛文件系统异常。 */
    ~TemporaryDatabaseFile() {
        std::error_code error;
        std::filesystem::remove(_config._filePath, error);
    }
    SQLiteConfig _config;  // 本用例独有文件路径，数据库对象先于此文件清理对象销毁。
};

// 为每个用例准备独立的内存数据库和相同表结构，连接析构时自动回收，数据不会跨用例保留。
class SQLiteDatabaseTest : public testing::Test {
protected:
    /** @brief 每个用例开始前打开内存数据库并创建 records 表，供参数、结果和事务测试使用。 */
    void SetUp() override {
        //1.为当前用例单独建立内存连接，避免其他用例的数据影响断言
        SQLiteConfig config;
        config._filePath = ":memory:";
        _database.reset(new SQLiteDatabase(config));
        _database->connect();

        //2.创建涵盖整数、文本、浮点和标记值的表，所有夹具用例从空表开始。
        _database->executeUpdate(
            "CREATE TABLE records (id INTEGER PRIMARY KEY, value TEXT, score REAL, flag INTEGER);");
    }
    std::unique_ptr<SQLiteDatabase> _database;  // 每个测试独占内存数据库。
};

/** @brief 检查预编译参数往返，预期长文本、内部空字符、空串及 NULL 保留，类似 SQL 的文本按普通数据保存。 */
TEST_F(SQLiteDatabaseTest, PreparedValuesPreserveNullEmptyLongAndInjectionText) {
    //1.插入长文本、中文、空字符、布尔值和 NULL，并把看似删表的内容作为字符串参数传入
    const std::string longValue = std::string(20000, 'x') + std::string("\0中文;--", 10);
    EXPECT_EQ(_database->executePreparedUpdate("INSERT INTO records VALUES (?, ?, ?, ?);",
        {1, longValue, 2.5, true})._affectedRows, 1U);
    _database->executePreparedUpdate("INSERT INTO records VALUES (?, ?, ?, ?);", {2, "", nullptr, false});
    _database->executePreparedUpdate("INSERT INTO records VALUES (?, ?, ?, ?);",
        {3, "x'); DROP TABLE records; --", nullptr, nullptr});

    //2.绑定查询条件并按主键读取，先确认三行都存在，再逐项检查原值、类型和查询影响行数。
    const auto result = _database->executePreparedQuery("SELECT * FROM records WHERE id>? ORDER BY id;", {0});
    ASSERT_EQ(result.getRowCount(), 3U);
    EXPECT_EQ(result.getRow(0)[1].asString(), longValue);
    EXPECT_DOUBLE_EQ(result.getRow(0)[2].asDouble(), 2.5);
    EXPECT_EQ(result.getRow(0)[3].asInt(), 1);
    EXPECT_EQ(result.getRow(1)[1].getType(), ParamType::STRING);
    EXPECT_EQ(result.getRow(1)[1].asString(), "");
    EXPECT_TRUE(result.getRow(1)[2].isNull());
    EXPECT_TRUE(result.getRow(2)[3].isNull());
    EXPECT_EQ(result._affectedRows, 0U);
}

/** @brief 检查事务开启、回滚和提交，预期拒绝嵌套，回滚不留数据，提交保留数据，无事务时提交报错。 */
TEST_F(SQLiteDatabaseTest, TransactionsCommitRollbackAndRejectNesting) {
    //1.事务中插入后尝试重复开启，预期嵌套错误；随后两次回滚验证重复清理不影响结果
    _database->beginTransaction();
    _database->executePreparedUpdate("INSERT INTO records(id) VALUES (?);", {1});
    expectError([&] { _database->beginTransaction(); }, chat2Data::ErrorCode::DB_TRANSACTION_ERROR);
    _database->rollback();
    _database->rollback();
    EXPECT_EQ(_database->executeQuery("SELECT * FROM records;").getRowCount(), 0U);

    //2.开启新事务并提交另一条记录，预期仅保留提交的数据，再次提交则报告没有事务。
    _database->beginTransaction();
    _database->executePreparedUpdate("INSERT INTO records(id) VALUES (?);", {2});
    _database->commit();
    EXPECT_EQ(_database->executeQuery("SELECT * FROM records;").getRowCount(), 1U);
    expectError([&] { _database->commit(); }, chat2Data::ErrorCode::DB_TRANSACTION_ERROR);

    //3.建表属于结构操作，结果中的数据影响行数应为 0。
    EXPECT_EQ(_database->executeUpdate("CREATE TABLE extra(id INTEGER);")._affectedRows, 0U);
}

/** @brief 连续触发绑定、编译和执行错误，预期错误码明确，失败后语句资源已释放且连接仍可正常查询。 */
TEST_F(SQLiteDatabaseTest, FailedOperationsReleaseStatementsAndKeepConnectionUsable) {
    //1.先保存一条主键记录，多次触发主键冲突、参数缺失和不存在列，检查失败路径能重复执行
    _database->executeUpdate("INSERT INTO records(id) VALUES (1);");
    for (int index = 0; index < 30; ++index) {
        expectError([&] { _database->executePreparedUpdate("INSERT INTO records(id) VALUES (?);", {1}); },
                    chat2Data::ErrorCode::DB_QUERY_ERROR);
        expectError([&] { _database->executePreparedQuery("SELECT ?;", {}); },
                    chat2Data::ErrorCode::DB_BIND_ERROR);
        expectError([&] { _database->executeQuery("SELECT missing FROM records;"); },
                    chat2Data::ErrorCode::DB_PREPARE_ERROR);
    }

    //2.查询入口拒绝修改语句，禁止删除数据库，当前不支持的二进制结果也必须明确报错。
    expectError([&] { _database->executeQuery("DELETE FROM records;"); }, chat2Data::ErrorCode::DB_INVALID_SQL);
    expectError([&] { _database->executeUpdate("DROP DATABASE forbidden;"); }, chat2Data::ErrorCode::DB_DANGEROUS_SQL);
    expectError([&] { _database->executeQuery("SELECT X'00';"); }, chat2Data::ErrorCode::DB_UNSUPPORTED_VALUE);

    //3.重新查询并探测连接，预期原记录仍在，前面的错误未使当前连接失效。
    EXPECT_EQ(_database->executeQuery("SELECT COUNT(*) FROM records;").getRow(0)[0].asInt(), 1);
    EXPECT_TRUE(_database->testConnection());
}

/** @brief 检查零行查询及 RETURNING 结果，预期空结果仍有列信息，修改返回数据与影响行数一致，名称引用正确。 */
TEST_F(SQLiteDatabaseTest, EmptyResultsAndReturningHaveCorrectMetadataAndCounts) {
    //1.查询不存在的记录，预期成功且零行，列名仍按 SELECT 顺序返回
    const auto empty = _database->executeQuery("SELECT id, value FROM records WHERE id=99;");
    EXPECT_TRUE(empty.isSuccess());
    EXPECT_EQ(empty.getRowCount(), 0U);
    EXPECT_EQ(empty._columnNames, std::vector<std::string>({"id", "value"}));

    //2.RETURNING 让修改语句返回刚写入的 id，检查驱动完整读取后才报告一行修改成功。
    const auto changed = _database->executePreparedUpdate("INSERT INTO records(id) VALUES (?) RETURNING id;", {7});
    EXPECT_EQ(changed._affectedRows, 1U);
    ASSERT_EQ(changed.getRowCount(), 1U);
    EXPECT_EQ(changed.getRow(0)[0].asInt(), 7);
    _database->executeUpdate("DELETE FROM records;");
    EXPECT_EQ(_database->executeQuery("SELECT * FROM records;").getRowCount(), 0U);

    //3.合法中文名称使用双引号包住，名称中直接夹带引号则拒绝。
    EXPECT_EQ(_database->quoteIdentifier("中文-列"), "\"中文-列\"");
    expectError([&] { _database->quoteIdentifier("bad\"name"); }, chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
}

/** @brief 检查关闭和重连内存数据库，预期重复关闭无错误，未连接时拒绝查询，重连得到不含旧表的新数据库。 */
TEST_F(SQLiteDatabaseTest, DisconnectIsIdempotentAndReconnectUsesNewMemoryDatabase) {
    //1.连续关闭两次，确认本地状态和探测均不可用，执行接口报告未连接
    _database->disconnect();
    _database->disconnect();
    EXPECT_FALSE(_database->isConnected());
    EXPECT_FALSE(_database->testConnection());
    expectError([&] { _database->executeQuery("SELECT 1;"); }, chat2Data::ErrorCode::DB_NOT_CONNECTED);

    //2.:memory: 数据只属于之前的连接，重新连接后探测成功，但原 records 表应不存在。
    _database->connect();
    EXPECT_TRUE(_database->testConnection());
    expectError([&] { _database->executeQuery("SELECT * FROM records;"); }, chat2Data::ErrorCode::DB_PREPARE_ERROR);
}

/** @brief 检查通过 SELECT 调用 SQLite 结构查询函数，预期能读取列定义与索引列表，函数名不被误当成表名。 */
TEST_F(SQLiteDatabaseTest, MetadataQueriesReadColumnAndIndexDefinitionsThroughSelect) {
    //1.把表名作为结构查询函数的参数绑定，检查四列及主键标记，区别于把表名当作 SQL 占位符
    const auto columns = _database->executePreparedQuery(
        "SELECT name, type, pk FROM pragma_table_info(?) ORDER BY cid;", {"records"});
    ASSERT_EQ(columns.getRowCount(), 4U);
    EXPECT_EQ(columns.getRow(0)[0].asString(), "id");
    EXPECT_EQ(columns.getRow(0)[2].asInt(), 1);
    EXPECT_EQ(columns.getRow(1)[1].asString(), "TEXT");

    //2.创建一个索引并读取索引列表，确认名称一致后删除，覆盖结构修改与结构查询的衔接。
    _database->executeUpdate("CREATE INDEX score_index ON records(score);");
    const auto indexes = _database->executePreparedQuery("SELECT name FROM pragma_index_list(?);", {"records"});
    ASSERT_EQ(indexes.getRowCount(), 1U);
    EXPECT_EQ(indexes.getRow(0)[0].asString(), "score_index");
    _database->executeUpdate("DROP INDEX score_index;");
}

/** @brief 检查文件数据库关闭时的事务清理，预期重新打开后表仍存在，但未提交的记录已回滚。 */
TEST(SQLiteFileTest, ClosingConnectionRollsBackUncommittedChanges) {
    //1.先创建唯一临时路径，连接在内层作用域销毁，保证最终删文件时已没有打开的数据库对象
    TemporaryDatabaseFile file;
    {
        SQLiteDatabase database(file._config);
        database.connect();
        database.executeUpdate("CREATE TABLE records(id INTEGER);");
        database.beginTransaction();
        database.executeUpdate("INSERT INTO records VALUES (1);");
    }

    //2.重新打开同一文件，能查询到原表但没有未提交的数据，说明连接析构完成了事务清理。
    {
        SQLiteDatabase database(file._config);
        database.connect();
        EXPECT_EQ(database.executeQuery("SELECT * FROM records;").getRowCount(), 0U);
    }
}

/** @brief 使用普通文本冒充数据库文件，预期 connect 阶段报告连接错误，失败后本地状态保持未连接。 */
TEST(SQLiteFileTest, CorruptFileFailsDuringConnectAndReleasesHandle) {
    //1.把非 SQLite 内容写入临时文件，离开作用域关闭文件流后再尝试连接
    TemporaryDatabaseFile file;
    {
        std::ofstream output(file._config._filePath, std::ios::binary);
        output << "This file is not a SQLite database";
    }

    //2.连接探测必须实际读取文件结构，不能仅因打开了文件句柄就报告成功。
    SQLiteDatabase database(file._config);
    expectError([&] { database.connect(); }, chat2Data::ErrorCode::DB_CONNECTION_ERROR);
    EXPECT_FALSE(database.isConnected());
}

/** @brief 两个连接竞争同一文件的写锁，预期第二次写入先失败，持锁事务回滚后该连接可以再次写入。 */
TEST(SQLiteFileTest, BusyWriterFailureDoesNotLeakLocksOrStatements) {
    //1.两个连接打开同一临时文件，第一个连接在事务中写入并持有写锁
    TemporaryDatabaseFile file;
    SQLiteDatabase writer(file._config);
    SQLiteDatabase second(file._config);
    writer.connect();
    writer.executeUpdate("CREATE TABLE records(id INTEGER);");
    second.connect();
    writer.beginTransaction();
    writer.executeUpdate("INSERT INTO records VALUES (1);");

    //2.第二个连接等待超过驱动配置的锁等待时间后报错，失败语句不应残留资源影响后续操作。
    expectError([&] { second.executeUpdate("INSERT INTO records VALUES (2);"); },
                chat2Data::ErrorCode::DB_QUERY_ERROR);

    //3.第一个连接回滚释放写锁，第二个连接再次写入成功，最终只保留已成功写入的那条记录。
    writer.rollback();
    second.executeUpdate("INSERT INTO records VALUES (2);");
    EXPECT_EQ(second.executeQuery("SELECT COUNT(*) FROM records;").getRow(0)[0].asInt(), 1);
}

/** @brief 检查延迟到提交时才校验的外键错误，预期提交失败仍可回滚，最终不保留违规记录。 */
TEST_F(SQLiteDatabaseTest, DeferredConstraintFailureCanBeRolledBackAfterCommitFails) {
    //1.创建父子表并把外键设为延迟校验，使引用不存在父记录的插入先成功，在 commit 时才报错
    _database->executeUpdate("CREATE TABLE parent(id INTEGER PRIMARY KEY);");
    _database->executeUpdate(
        "CREATE TABLE child(parent_id INTEGER REFERENCES parent(id) DEFERRABLE INITIALLY DEFERRED);");
    _database->beginTransaction();
    _database->executeUpdate("INSERT INTO child VALUES (99);");

    //2.失败的提交不能让驱动误以为事务已结束，随后 rollback 应清除插入，查询结果为零行。
    expectError([&] { _database->commit(); }, chat2Data::ErrorCode::DB_TRANSACTION_ERROR);
    _database->rollback();
    EXPECT_EQ(_database->executeQuery("SELECT * FROM child;").getRowCount(), 0U);
}

/** @brief 使用父目录不存在的文件位置，预期连接失败且状态未连接，驱动不会为配置自动创建父目录。 */
TEST(SQLiteFileTest, InvalidLocationReportsConnectionFailure) {
    //1.准备没有父目录的路径，配置文本本身合法，把文件系统错误留给 connect 报告
    SQLiteConfig config;
    config._filePath = "/nonexistent_chat2data_directory/missing.db";
    SQLiteDatabase database(config);

    //2.确认返回项目连接错误，而不是把部分创建的句柄当作可用连接。
    expectError([&] { database.connect(); }, chat2Data::ErrorCode::DB_CONNECTION_ERROR);
    EXPECT_FALSE(database.isConnected());
}

}  // namespace
}  // namespace test
}  // namespace databaseService
