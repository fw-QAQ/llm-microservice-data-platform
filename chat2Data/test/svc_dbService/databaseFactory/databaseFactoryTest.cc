#include <atomic>
#include <thread>

#include <gtest/gtest.h>

#include "databaseFactory.h"
#include "sqliteDatabase.h"
#include "testSupport.h"

namespace databaseService {
namespace test {
namespace {

/** @brief 检查内置驱动及创建失败分支，预期创建后尚未连接，配置类型不符、未知类型和空创建函数分别报错。 */
TEST(DatabaseFactoryTest, DefaultsMismatchAndUnknownTypeAreExplicit) {
    //1.内置 MySQL 和 SQLite 应已注册；创建 SQLite 驱动只构造对象，不隐式打开连接
    auto& factory = DatabaseFactory::getInstance();
    EXPECT_TRUE(factory.isSupported(DBType::MYSQL));
    EXPECT_TRUE(factory.isSupported(DBType::SQLITE));
    SQLiteConfig config;
    config._filePath = ":memory:";
    auto database = factory.createDatabase(DBType::SQLITE, config);
    EXPECT_FALSE(database->isConnected());

    //2.用 SQLite 配置请求 MySQL，再使用测试保留的未注册类型和空函数，核对各自的项目错误码。
    expectError([&] { factory.createDatabase(DBType::MYSQL, config); }, chat2Data::ErrorCode::DB_FACTORY_ERROR);
    expectError([&] { factory.createDatabase(static_cast<DBType>(900), config); },
                chat2Data::ErrorCode::DB_UNSUPPORTED_DATABASE);
    expectError([&] { factory.registerDriver(static_cast<DBType>(901), DatabaseFactory::Creator()); },
                chat2Data::ErrorCode::DB_FACTORY_ERROR);
}

/** @brief 检查自定义创建函数可以再次查询工厂，预期不因重复加锁卡住，重复注册拒绝且原创建方式仍可用。 */
TEST(DatabaseFactoryTest, RegisteredCreatorCanReenterFactoryWithoutHoldingRegistryLock) {
    //1.注册独立的测试类型，在创建回调中再次查询工厂，验证实际构造发生在注册表锁释放之后
    auto& factory = DatabaseFactory::getInstance();
    const auto type = static_cast<DBType>(902);
    factory.registerDriver(type, [](const DBConfig& config) -> std::unique_ptr<IDatabase> {
        if (!DatabaseFactory::getInstance().isSupported(DBType::SQLITE)) {
            return nullptr;
        }
        return std::unique_ptr<IDatabase>(new SQLiteDatabase(dynamic_cast<const SQLiteConfig&>(config)));
    });

    //2.尝试用另一个回调覆盖同一类型，预期报告重复注册，不改变原创建函数。
    expectError([&] { factory.registerDriver(type, [](const DBConfig&) { return nullptr; }); },
                chat2Data::ErrorCode::DB_FACTORY_ERROR);

    //3.用保留的创建函数构造并连接内存数据库，确认回调可完成且连接能够使用。
    SQLiteConfig config;
    config._filePath = ":memory:";
    auto database = factory.createDatabase(type, config);
    database->connect();
    EXPECT_TRUE(database->testConnection());
    EXPECT_TRUE(factory.isSupported(type));
}

/** @brief 检查并发创建与参数读取，预期 8 个线程各完成 20 次独立连接查询，累计得到 160 次正确结果。 */
TEST(DatabaseFactoryTest, ConcurrentCreationKeepsEachConnectionIndependent) {
    //1.准备线程共享的原子计数，每个线程自行创建和使用数据库，不共享同一个连接对象
    std::atomic<int> completed(0);
    std::vector<std::thread> workers;
    for (int index = 0; index < 8; ++index) {
        workers.emplace_back([&completed, index] {
            SQLiteConfig config;
            config._filePath = ":memory:";

            //2.每次创建新的内存数据库，绑定本线程编号并读回，值匹配才计为一次完成。
            for (int iteration = 0; iteration < 20; ++iteration) {
                auto database = DatabaseFactory::getInstance().createDatabase(DBType::SQLITE, config);
                database->connect();
                const auto result = database->executePreparedQuery("SELECT ?;", {index});
                if (result.getRow(0)[0].asInt() == index) {
                    ++completed;
                }
            }
        });
    }

    //3.等待全部线程结束后再检查计数，避免主线程在查询尚未完成时读取结果。
    for (auto& worker : workers) {
        worker.join();
    }
    EXPECT_EQ(completed.load(), 160);
}

}  // namespace
}  // namespace test
}  // namespace databaseService
