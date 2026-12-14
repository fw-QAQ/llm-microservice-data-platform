#pragma once

#include <memory>

#include <bite_scaffold/rpc.h>
#include <gtest/gtest.h>

#include "dbBusiness.h"
#include "databaseFactory.h"
#include "testSupport.h"

namespace databaseService {
namespace test {

// 不依赖外部后端的业务夹具，每个用例有独立 SQLite 内存库和真实驱动。
class BusinessTest : public testing::Test {
protected:
    /** @brief 建立独立连接和含中文字段、空值及原始索引的样本表。 */
    void SetUp() override {
        _manager = std::make_shared<DBConnMgr>();
        _channels = std::make_shared<biterpc::SvcChannels>();
        SQLiteConfig config;
        config._filePath = ":memory:";
        std::unique_ptr<IDatabase> database = DatabaseFactory::getInstance().createDatabase(DBType::SQLITE, config);
        database->connect();
        database->executeUpdate("CREATE TABLE 商品 (id INTEGER PRIMARY KEY, 价格 INTEGER, 备注 TEXT);");
        database->executeUpdate("INSERT INTO 商品 VALUES (1, 100, '商品'), (2, 200, NULL);");
        database->executeUpdate("CREATE INDEX 原始价格索引 ON 商品(价格);");
        _connectionId = _manager->createConnection("alice", DBType::SQLITE, std::move(database));
        _connection = _manager->getConnection(_connectionId);
        _business = std::make_shared<DBBusiness>(_manager, _channels, MySQLConfig());
    }
    /** @brief 业务析构先清理副本和驱动，再释放连接记录；用例不创建全局默认连接。 */
    void TearDown() override {
        _business.reset();
        _connection.reset();
        _manager.reset();
    }
    std::shared_ptr<DBConnMgr> _manager;  // 每用例连接索引。
    std::shared_ptr<biterpc::SvcChannels> _channels;  // 可登记本机测试 RPC 节点。
    std::shared_ptr<ConnInfo> _connection;  // 当前用例的普通连接。
    std::string _connectionId;  // 所属用户 alice 的连接 ID。
    std::shared_ptr<DBBusiness> _business;  // 被测业务对象。
};

}  // namespace test
}  // namespace databaseService
