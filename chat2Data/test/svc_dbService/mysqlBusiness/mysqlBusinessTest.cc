#include <cstdlib>

#include "serviceTestSupport.h"
#include "utils.h"

namespace databaseService {
namespace test {
namespace {

// 只操作用例唯一名称的真实 MySQL 表；缺少配置明确跳过，配置存在但连接失败视为失败。
class MySQLBusinessTest : public testing::Test {
protected:
    /** @brief 从环境取得 MySQL 认证，在指定库中创建独立样本表，不打印密码。 */
    void SetUp() override {
        const char* host = std::getenv("CHAT2DATA_MYSQL_HOST");
        const char* user = std::getenv("CHAT2DATA_MYSQL_USER");
        const char* name = std::getenv("CHAT2DATA_MYSQL_DATABASE");
        if (!host || !user || !name) {
            GTEST_SKIP() << "真实 MySQL 业务测试需要 CHAT2DATA_MYSQL_HOST/USER/DATABASE";
        }
        MySQLConfig config;
        config._host = host;
        config._user = user;
        config._database = name;
        const char* password = std::getenv("CHAT2DATA_MYSQL_PASSWORD");
        config._password = password ? password : "";
        const char* port = std::getenv("CHAT2DATA_MYSQL_PORT");
        if (port) {
            config._port = static_cast<unsigned int>(std::stoul(port));
        }
        std::unique_ptr<IDatabase> database = DatabaseFactory::getInstance().createDatabase(DBType::MYSQL, config);
        database->connect();
        _manager = std::make_shared<DBConnMgr>();
        _id = _manager->createConnection("alice", DBType::MYSQL, std::move(database));
        _connection = _manager->getConnection(_id);
        _business = std::make_shared<DBBusiness>(_manager, std::make_shared<biterpc::SvcChannels>(), config);
        _table = "business_test_" + chat2Data::Utils::uuid();
        _connection->_database->executeUpdate("CREATE TABLE " + _table
            + " (id BIGINT AUTO_INCREMENT PRIMARY KEY, 价格 DECIMAL(12,2), 备注 TEXT, INDEX price_index(价格))"
              " ENGINE=InnoDB;");
        _connection->_database->executeUpdate("INSERT INTO " + _table + " (价格, 备注) VALUES (100.25, '商品');");
    }
    /** @brief 仅清理本用例创建的唯一原表和已登记副表，清理失败记录 gtest 失败。 */
    void TearDown() override {
        if (_business && !_table.empty()) {
            try {
                const chat2Data::DatabaseService::DropTableExcelResult result =
                    _business->dropTableExcel(_id, {_table});
                EXPECT_EQ(result.failed_tables_size(), 0);
                _business->shutdown();
            } catch (const std::exception& error) {
                ADD_FAILURE() << "MySQL 测试表清理失败: " << error.what();
            }
        }
        _business.reset();
    }
    std::shared_ptr<DBConnMgr> _manager;  // 独立的测试连接管理器。
    std::shared_ptr<ConnInfo> _connection;  // 实际 MySQL 驱动。
    std::shared_ptr<DBBusiness> _business;  // 被测业务对象。
    std::string _id;  // alice 的连接 ID。
    std::string _table;  // 本用例唯一原表。
};

/** @brief MySQL LIKE 副本保留主键和索引，UPDATE、ALTER、DROP INDEX 均不改动原始对象。 */
TEST_F(MySQLBusinessTest, CopiesStructureAndIsolatesDataAndIndexChanges) {
    //1.修改副表后原始 DECIMAL 保持精确字符串
    bool query = false;
    _business->executeSQL(_id, "UPDATE " + _table + " SET 价格 = 80.50;", query);
    const std::vector<std::string> copies = _business->getConnTempTables(_id);
    ASSERT_EQ(copies.size(), 1U);
    EXPECT_EQ(_business->getTableData(_id, copies[0], 1, 50)._data.getRow(0)[1].asString(), "80.50");
    EXPECT_EQ(_business->getTableData(_id, _table, 1, 50)._data.getRow(0)[1].asString(), "100.25");
    //2.结构修改与索引删除在最新副本中执行，原表定义保持完整
    _business->executeSQL(_id, "ALTER TABLE " + _table + " ADD COLUMN 新列 INT DEFAULT 1;", query);
    EXPECT_EQ(_business->getTableData(_id, _table, 1, 50)._data.getColumnCount(), 3U);
    _business->executeSQL(_id, "DROP INDEX price_index ON " + _table + ";", query);
    EXPECT_NE(_business->getTableStruct(_id, _table).find("price_index"), std::string::npos);
    EXPECT_NE(_business->getTableStruct(_id, _table).find("AUTO_INCREMENT"), std::string::npos);
}

}  // namespace
}  // namespace test
}  // namespace databaseService
