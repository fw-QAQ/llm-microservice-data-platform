#include <atomic>
#include <filesystem>
#include <thread>

#include "serviceTestSupport.h"
#include "utils.h"

namespace databaseService {
namespace test {
namespace {

/** @brief 修改只作用于副表，原表、字符串值和同名业务文字保持不变，连续修改重新复制原始数据。 */
TEST_F(BusinessTest, ModificationsResetCopyAndQueriesKeepOriginal) {
    //1.修改价格后读取副表，验证原表仍为 100，文本里的表名没有被替换
    bool query = true;
    const QueryResult updated = _business->executeSQL(_connectionId,
        "UPDATE 商品 SET 价格 = 80 WHERE 备注 = '商品';", query, "alice");
    EXPECT_FALSE(query);
    EXPECT_EQ(updated._affectedRows, 1U);
    const std::vector<std::string> first = _business->getConnTempTables(_connectionId, "alice");
    ASSERT_EQ(first.size(), 1U);
    EXPECT_EQ(_business->getTableData(_connectionId, first[0], 0, 0)._data.getRow(0)[1].asInt(), 80);
    EXPECT_EQ(_business->getTableData(_connectionId, "商品", 0, 0)._data.getRow(0)[1].asInt(), 100);

    //2.第二次只修改备注，副表的价格应恢复原值，旧副表已删除
    _business->executeSQL(_connectionId, "UPDATE 商品 SET 备注 = '新内容' WHERE id = 1;", query, "alice");
    const std::vector<std::string> second = _business->getConnTempTables(_connectionId);
    ASSERT_EQ(second.size(), 1U);
    EXPECT_NE(first[0], second[0]);
    EXPECT_EQ(_business->getTableData(_connectionId, second[0], 1, 50)._data.getRow(0)[1].asInt(), 100);
    const QueryResult original = _business->executeSQL(_connectionId, "SELECT * FROM 商品 ORDER BY id;", query);
    EXPECT_TRUE(query);
    EXPECT_EQ(original.getRow(0)[2].asString(), "商品");
    EXPECT_TRUE(original.getRow(1)[2].isNull());
    EXPECT_EQ(_business->listTables(_connectionId), std::vector<std::string>{"商品"});
}

/** @brief 允许 ALTER 和索引修改，原始表结构与原始索引均不被改动。 */
TEST_F(BusinessTest, AlterAndIndexChangesAreIsolated) {
    //1.副表增加字段，原表列数保持三列
    bool query = false;
    _business->executeSQL(_connectionId, "ALTER TABLE 商品 ADD COLUMN 新列 TEXT;", query);
    std::vector<std::string> temporary = _business->getConnTempTables(_connectionId);
    ASSERT_EQ(temporary.size(), 1U);
    EXPECT_EQ(_business->getTableData(_connectionId, temporary[0], 1, 10)._data.getColumnCount(), 4U);
    EXPECT_EQ(_business->getTableData(_connectionId, "商品", 1, 10)._data.getColumnCount(), 3U);

    //2.删除副表对应索引，再创建新的副表索引，均不改变原始索引
    _business->executeSQL(_connectionId, "DROP INDEX 原始价格索引;", query);
    const QueryResult indexes = _connection->_database->executeQuery(
        "SELECT name FROM sqlite_master WHERE type = 'index' AND tbl_name = '商品';");
    ASSERT_EQ(indexes.getRowCount(), 1U);
    EXPECT_EQ(indexes.getRow(0)[0].asString(), "原始价格索引");
    EXPECT_NO_THROW(_business->executeSQL(_connectionId, "CREATE INDEX 新索引 ON 商品(备注);", query));
}

/** @brief ALTER 重命名目标仍使用内部副表名，不占用用户给出的业务名称或改动原表。 */
TEST_F(BusinessTest, RenameTableRemainsInsideManagedCopies) {
    //1.重命名副本，管理器记录实际存在的新副表名称
    bool query = false;
    _business->executeSQL(_connectionId, "ALTER TABLE 商品 RENAME TO 新商品;", query);
    const std::vector<std::string> temporary = _business->getConnTempTables(_connectionId);
    ASSERT_EQ(temporary.size(), 1U);
    EXPECT_EQ(temporary[0].find("新商品_temp_"), 0U);
    //2.原表仍保留，用户给出的新名称不会成为另一张可误认为原表的数据表
    EXPECT_EQ(_business->getTableData(_connectionId, temporary[0], 1, 10)._totalRows, 2);
    EXPECT_EQ(_business->listTables(_connectionId), std::vector<std::string>{"商品"});
}

/** @brief AI 建表、多语句和危险 SQL 被拒绝，执行失败后副表清理，原表保持完整。 */
TEST_F(BusinessTest, InvalidSqlAndFailedWritesLeaveOriginalUntouched) {
    bool query = false;
    //1.分别触发业务建表限制、驱动单语句规则和永久禁止操作
    expectError([&] { _business->executeSQL(_connectionId, "CREATE TABLE 禁止表(id INTEGER);", query); },
        chat2Data::ErrorCode::DB_INVALID_SQL);
    expectError([&] { _business->executeSQL(_connectionId, "DELETE FROM 商品; SELECT 1;", query); },
        chat2Data::ErrorCode::DB_INVALID_SQL);
    expectError([&] { _business->executeSQL(_connectionId, "DROP DATABASE forbidden;", query); },
        chat2Data::ErrorCode::DB_DANGEROUS_SQL);
    //2.主键冲突只发生于副表，失败后没有半成品映射
    EXPECT_THROW(_business->executeSQL(_connectionId, "INSERT INTO 商品 VALUES (1, 1, '重复');", query),
        chat2Data::Chat2DataException);
    EXPECT_TRUE(_business->getConnTempTables(_connectionId).empty());
    EXPECT_EQ(_business->getTableData(_connectionId, "商品", 1, 50)._totalRows, 2);
}

/** @brief 删除表也只删除副表，并从修改状态中移除已不存在的副表。 */
TEST_F(BusinessTest, DropSqlKeepsOriginalAndDoesNotListMissingCopy) {
    bool query = false;
    _business->executeSQL(_connectionId, "DROP TABLE 商品;", query);
    EXPECT_TRUE(_business->getConnTempTables(_connectionId).empty());
    EXPECT_EQ(_business->getTableData(_connectionId, "商品", 1, 50)._totalRows, 2);
}

/** @brief 同一个原表名可以切换查看修改前后的数据，总行数、总页数和当前页都来自选中的表。 */
TEST_F(BusinessTest, ForceOriginalSelectsSameTableForCountAndPage) {
    //1.还没有副表时，即使希望查看修改结果，也应读到原表的两行数据
    const TableDataResult initial = _business->getTableData(_connectionId, "商品", 1, 1, "alice", false);
    EXPECT_EQ(initial._totalRows, 2);

    //2.只从副表删除第一行。副表只剩一页，第一页应直接返回第二件商品
    bool query = false;
    _business->executeSQL(_connectionId, "DELETE FROM 商品 WHERE id = 1;", query, "alice");
    const TableDataResult modified = _business->getTableData(_connectionId, "商品", 1, 1, "alice", false);
    EXPECT_EQ(modified._totalRows, 1);
    EXPECT_EQ(modified._totalPages, 1);
    ASSERT_EQ(modified._data.getRowCount(), 1U);
    EXPECT_EQ(modified._data.getRow(0)[0].asInt(), 2);

    //3.强制读原表后，第一件商品仍在，总页数恢复为两页
    const TableDataResult original = _business->getTableData(_connectionId, "商品", 1, 1, "alice", true);
    EXPECT_EQ(original._totalRows, 2);
    EXPECT_EQ(original._totalPages, 2);
    ASSERT_EQ(original._data.getRowCount(), 1U);
    EXPECT_EQ(original._data.getRow(0)[0].asInt(), 1);
}

/** @brief 分页和采样使用默认值，空页保留列结构，非法参数和跨用户请求明确报错。 */
TEST_F(BusinessTest, PaginationMetadataSamplingAndOwnership) {
    //1.检查分页、建表定义和默认采样 JSON
    const TableDataResult page = _business->getTableData(_connectionId, "商品", 2, 1, "alice");
    EXPECT_EQ(page._totalRows, 2);
    EXPECT_EQ(page._totalPages, 2);
    ASSERT_EQ(page._data.getRowCount(), 1U);
    EXPECT_EQ(page._data.getRow(0)[0].asInt(), 2);
    const TableDataResult empty = _business->getTableData(_connectionId, "商品", 3, 1);
    EXPECT_EQ(empty._data.getRowCount(), 0U);
    EXPECT_EQ(empty._data.getColumnCount(), 3U);
    EXPECT_NE(_business->getTableStruct(_connectionId, "商品").find("PRIMARY KEY"), std::string::npos);
    EXPECT_NE(_business->getSampleData(_connectionId, "商品", 0).find("null"), std::string::npos);
    //2.非法页码、超大页容量和跨用户访问不执行查询
    expectError([&] { _business->getTableData(_connectionId, "商品", -1, 50); },
        chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    expectError([&] { _business->getTableData(_connectionId, "商品", 1, 1001); },
        chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    expectError([&] { _business->listTables(_connectionId, "bob"); }, chat2Data::ErrorCode::DB_ACCESS_DENIED);
}

/** @brief 101 行跨越两个导入批次，业务 id 允许重复，独立主键由数据库自动生成。 */
TEST_F(BusinessTest, ImportBatchesAndAutomaticallyAssignsIndependentPrimaryKey) {
    //1.Excel 本身含 id，系统选择 __row_id 并保留业务 id 的原始内容
    chat2Data::excelParseService::WorksheetData worksheet;
    worksheet.set_name("导入数据");
    worksheet.set_total_cols(2);
    worksheet.set_total_rows(101);
    chat2Data::excelParseService::ProtoColumnInfo& id = *worksheet.add_columns();
    id.set_name("id");
    id.set_type("TEXT");
    chat2Data::excelParseService::ProtoColumnInfo& value = *worksheet.add_columns();
    value.set_name("值");
    value.set_type("BIGINT");
    for (int index = 0; index < 101; ++index) {
        chat2Data::excelParseService::RowData& row = *worksheet.add_rows();
        row.add_cells()->set_type("String");
        row.mutable_cells(0)->set_value("业务重复id");
        row.add_cells()->set_type("Integer");
        row.mutable_cells(1)->set_value(std::to_string(index));
    }
    //2.导入后主键从 1 递增到 101，原 Excel id 不需要唯一
    EXPECT_EQ(_business->importExcelData(_connectionId, "导入数据", worksheet), 101);
    const TableDataResult result = _business->getTableData(_connectionId, "导入数据", 1, 200);
    ASSERT_EQ(result._data.getRowCount(), 101U);
    EXPECT_EQ(result._data._columnNames[0], "__row_id");
    EXPECT_EQ(result._data.getRow(100)[0].asInt(), 101);
    EXPECT_EQ(result._data.getRow(100)[1].asString(), "业务重复id");
    EXPECT_THROW(_business->importExcelData(_connectionId, "导入数据", worksheet), chat2Data::Chat2DataException);
    EXPECT_EQ(_business->getTableData(_connectionId, "导入数据", 1, 200)._totalRows, 101);
}

/** @brief 空工作表仍可创建仅含自动主键的表，不需要用户提供行 ID。 */
TEST_F(BusinessTest, EmptyWorksheetCreatesOnlyAutomaticPrimaryKey) {
    //1.没有表头和数据行时只建立系统行主键
    chat2Data::excelParseService::WorksheetData worksheet;
    EXPECT_EQ(_business->importExcelData(_connectionId, "完全空表", worksheet), 0);
    //2.零行结果仍保留系统主键的列信息
    const TableDataResult result = _business->getTableData(_connectionId, "完全空表", 0, 0);
    EXPECT_EQ(result._totalRows, 0);
    ASSERT_EQ(result._data.getColumnCount(), 1U);
    EXPECT_EQ(result._data._columnNames[0], "id");
}

/** @brief 原生标量和解析器推断为布尔列的 yes 文本均正确绑定，空值与含引号文本保持完整。 */
TEST_F(BusinessTest, ImportPreservesScalarValuesAndConvertsBooleanText) {
    chat2Data::excelParseService::WorksheetData worksheet;
    worksheet.set_total_cols(3);
    worksheet.set_total_rows(1);
    //1.准备解析服务可能返回的文本布尔值、浮点数和空单元格
    const std::vector<std::pair<std::string, std::string>> columns = {
        {"是否启用", "BOOLEAN"}, {"数值", "DOUBLE"}, {"备注", "TEXT"}};
    for (const std::pair<std::string, std::string>& input : columns) {
        chat2Data::excelParseService::ProtoColumnInfo& column = *worksheet.add_columns();
        column.set_name(input.first);
        column.set_type(input.second);
    }
    chat2Data::excelParseService::RowData& row = *worksheet.add_rows();
    row.add_cells()->set_type("String");
    row.mutable_cells(0)->set_value(" YES ");
    row.add_cells()->set_type("Float");
    row.mutable_cells(1)->set_value("3.25");
    row.add_cells()->set_type("Empty");
    //2.经驱动读取后布尔为真，浮点值和 SQL NULL 得到保留
    ASSERT_EQ(_business->importExcelData(_connectionId, "标量", worksheet), 1);
    const TableDataResult result = _business->getTableData(_connectionId, "标量", 1, 10);
    ASSERT_EQ(result._data.getRowCount(), 1U);
    EXPECT_EQ(result._data.getRow(0)[1].asInt(), 1);
    EXPECT_DOUBLE_EQ(result._data.getRow(0)[2].asDouble(), 3.25);
    EXPECT_TRUE(result._data.getRow(0)[3].isNull());
}

/** @brief 第二批遇到非法整数时回滚全部数据并删除本次新表，不遗留首批已插入数据。 */
TEST_F(BusinessTest, BadImportRollsBackAndRemovesOnlyNewTable) {
    chat2Data::excelParseService::WorksheetData worksheet;
    worksheet.set_total_cols(1);
    worksheet.set_total_rows(101);
    worksheet.add_columns()->set_name("值");
    worksheet.mutable_columns(0)->set_type("BIGINT");
    //1.构造首批合法、第二批非法的类型化工作表
    for (int index = 0; index < 101; ++index) {
        chat2Data::excelParseService::ProtoCellData& cell = *worksheet.add_rows()->add_cells();
        cell.set_type("Integer");
        cell.set_value(index == 100 ? "不是整数" : "1");
    }
    //2.验证项目异常、失败表清理和既有表保留
    expectError([&] { _business->importExcelData(_connectionId, "失败导入", worksheet); },
        chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    EXPECT_EQ(_business->listTables(_connectionId), std::vector<std::string>{"商品"});
}

/** @brief 同一连接的并发修改串行执行，原表无变化且只保留一个最新副本。 */
TEST_F(BusinessTest, ConcurrentOperationsSerializeOnePhysicalConnection) {
    std::atomic<int> completed(0);
    std::vector<std::thread> workers;
    //1.每个线程发起独立修改，连接锁覆盖副本创建到 SQL 执行的完整过程
    for (int index = 0; index < 4; ++index) {
        workers.emplace_back([this, &completed, index] {
            bool query = false;
            try {
                _business->executeSQL(_connectionId, "UPDATE 商品 SET 价格 = " + std::to_string(index) + ";", query);
                ++completed;
            } catch (...) {
            }
        });
    }
    for (std::thread& worker : workers) {
        worker.join();
    }
    //2.所有操作完成，原表保留原始值，过期映射和副表没有逐次堆积
    EXPECT_EQ(completed.load(), 4);
    EXPECT_EQ(_business->getConnTempTables(_connectionId).size(), 1U);
    EXPECT_EQ(_business->getTableData(_connectionId, "商品", 1, 50)._data.getRow(0)[1].asInt(), 100);
}

/** @brief 模拟一小时后的扫描，普通连接被清理；持有操作锁的正在使用连接不会误删。 */
TEST_F(BusinessTest, ExpirySkipsActiveOperationsAndClosesIdleConnections) {
    const std::chrono::steady_clock::time_point future = std::chrono::steady_clock::now()
        + std::chrono::seconds(HOUR_1 + 1);
    //1.持锁模拟正在执行的数据库业务，扫描应跳过
    {
        std::lock_guard<std::mutex> lock(_connection->_operationMutex);
        bool skipped = false;
        std::thread scanner([this, future, &skipped] {
            skipped = _manager->getExpiredConnections(future).empty();
        });
        scanner.join();
        EXPECT_TRUE(skipped);
    }
    //2.释放操作锁后同一模拟时间会回收空闲连接，无需真实等待一小时
    _business->cleanExpiredConnections(future);
    EXPECT_FALSE(_manager->getConnection(_connectionId));
    EXPECT_FALSE(_connection->_database->isConnected());
    EXPECT_NO_THROW(_business->disconnectDatabase(_connectionId));
}

/** @brief 用户退出只清理该用户连接，其他用户的连接仍可使用；扫描线程可立即停止并重复停止。 */
TEST_F(BusinessTest, LogoutKeepsOtherUsersAndCleanupStopsPromptly) {
    SQLiteConfig config;
    config._filePath = ":memory:";
    std::unique_ptr<IDatabase> database = DatabaseFactory::getInstance().createDatabase(DBType::SQLITE, config);
    database->connect();
    const std::string other = _manager->createConnection("bob", DBType::SQLITE, std::move(database));
    //1.清理 alice 后 bob 的记录和驱动保持有效
    _business->deleteUserAllConn("alice");
    EXPECT_FALSE(_manager->getConnection(_connectionId));
    ASSERT_TRUE(_manager->getConnection(other));
    EXPECT_TRUE(_manager->getConnection(other)->_database->testConnection());
    //2.停止条件会唤醒五分钟等待，重复启动和停止不创建遗留线程
    _business->startCleanup();
    _business->startCleanup();
    const std::chrono::steady_clock::time_point begin = std::chrono::steady_clock::now();
    _business->stopCleanup();
    _business->stopCleanup();
    EXPECT_LT(std::chrono::steady_clock::now() - begin, std::chrono::seconds(1));
}

/** @brief 默认 Excel 连接不参与过期回收，用户退出只删除其副本，保留其他用户副本和原表。 */
TEST_F(BusinessTest, SharedExcelConnectionKeepsOriginalsAndOtherUsersCopies) {
    //1.为默认连接提供独立内存驱动，建立两张不同用户操作的工作表
    SQLiteConfig config;
    config._filePath = ":memory:";
    std::unique_ptr<IDatabase> database = DatabaseFactory::getInstance().createDatabase(DBType::SQLITE, config);
    database->connect();
    database->executeUpdate("CREATE TABLE 甲(id INTEGER);");
    database->executeUpdate("CREATE TABLE 乙(id INTEGER);");
    database->executeUpdate("INSERT INTO 甲 VALUES(1);");
    database->executeUpdate("INSERT INTO 乙 VALUES(2);");
    _manager->createConnection("", DBType::SQLITE, std::move(database), true);
    bool query = false;
    _business->executeSQL(EXCEL_DEFAULT_CONN_ID, "UPDATE 甲 SET id = 3;", query, "alice");
    _business->executeSQL(EXCEL_DEFAULT_CONN_ID, "UPDATE 乙 SET id = 4;", query, "bob");

    //2.同一原表名只对副表创建者自动切换。这里仅验证选表，文件归属由后续鉴权处理
    const TableDataResult own = _business->getTableData(EXCEL_DEFAULT_CONN_ID, "甲", 1, 10, "alice", false);
    EXPECT_EQ(own._data.getRow(0)[0].asInt(), 3);
    const TableDataResult other = _business->getTableData(EXCEL_DEFAULT_CONN_ID, "甲", 1, 10, "bob", false);
    EXPECT_EQ(other._data.getRow(0)[0].asInt(), 1);

    //3.alice 退出后只保留 bob 的副本，原表和默认连接继续存在且不被超时扫描回收
    _business->deleteUserAllConn("alice");
    EXPECT_TRUE(_business->getConnTempTables(EXCEL_DEFAULT_CONN_ID, "alice").empty());
    EXPECT_EQ(_business->getConnTempTables(EXCEL_DEFAULT_CONN_ID, "bob").size(), 1U);
    EXPECT_EQ(_business->getTableData(EXCEL_DEFAULT_CONN_ID, "甲", 1, 10)._data.getRow(0)[0].asInt(), 1);
    _business->cleanExpiredConnections(std::chrono::steady_clock::now() + std::chrono::seconds(HOUR_1 + 1));
    EXPECT_TRUE(_manager->getConnection(EXCEL_DEFAULT_CONN_ID));
}

/** @brief SQLite 本地文件由后端按业务 fileId 清理，先关闭句柄；只读连接拒绝修改。 */
TEST_F(BusinessTest, BackendOwnsLocalFileCleanupAndHonorsReadOnly) {
    //1.创建本用例独占目录和可再次打开的 SQLite 文件
    const std::filesystem::path directory = std::filesystem::temp_directory_path() / chat2Data::Utils::uuid();
    std::filesystem::create_directory(directory);
    SQLiteConfig config;
    config._filePath = (directory / "database.db").string();
    const std::filesystem::path sibling = directory / "another.db";
    {
        std::unique_ptr<IDatabase> writer = DatabaseFactory::getInstance().createDatabase(DBType::SQLITE, config);
        writer->connect();
        writer->executeUpdate("CREATE TABLE 原表(id INTEGER PRIMARY KEY);");
    }
    std::filesystem::copy_file(config._filePath, sibling);
    config._readonly = true;
    std::unique_ptr<IDatabase> reader = DatabaseFactory::getInstance().createDatabase(DBType::SQLITE, config);
    reader->connect();
    const std::string id = _manager->createConnection("alice", DBType::SQLITE, std::move(reader), false,
        "business-file-id", config._filePath);
    //2.普通查询可用，业务写入被拒绝，清理接口仅接收业务 ID，不接收任意本地路径
    EXPECT_EQ(_business->listTables(id, "alice"), std::vector<std::string>{"原表"});
    bool query = false;
    expectError([&] { _business->executeSQL(id, "DELETE FROM 原表;", query); }, chat2Data::ErrorCode::DB_READ_ONLY);
    _business->disconnectFile("alice", "business-file-id");
    EXPECT_FALSE(_manager->getConnection(id));
    //3.业务清理只删除本连接的数据库，同目录其他文件由本用例自行清理
    EXPECT_FALSE(std::filesystem::exists(config._filePath));
    EXPECT_TRUE(std::filesystem::exists(sibling));
    std::filesystem::remove(sibling);
    EXPECT_TRUE(std::filesystem::remove(directory));
}

/** @brief 批量删除同时处理原表和副表，无效名称单独列入失败，成功项继续完成。 */
TEST_F(BusinessTest, DropReportsPartialFailureWithoutDeletingUnrelatedTables) {
    bool query = false;
    _business->executeSQL(_connectionId, "UPDATE 商品 SET 价格 = 1;", query);
    const chat2Data::DatabaseService::DropTableExcelResult result = _business->dropTableExcel(
        _connectionId, {"商品", "非法;名称"});
    EXPECT_EQ(result.dropped_count(), 1);
    ASSERT_EQ(result.failed_tables_size(), 1);
    EXPECT_EQ(result.failed_tables(0), "非法;名称");
    EXPECT_TRUE(_business->getConnTempTables(_connectionId).empty());
    EXPECT_TRUE(_business->listTables(_connectionId).empty());
}

}  // namespace
}  // namespace test
}  // namespace databaseService
