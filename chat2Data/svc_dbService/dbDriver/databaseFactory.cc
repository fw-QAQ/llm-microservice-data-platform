#include "databaseFactory.h"
#include "errorHandler.h"
#include "mysqlDatabase.h"
#include "sqliteDatabase.h"

namespace databaseService {

DatabaseFactory::DatabaseFactory() {
    //1.先登记创建 MySQL 驱动的方法。调用时用 dynamic_cast 检查传来的配置确实属于 MySQL
    // 工厂接收的是公共基类 DBConfig。如果把 SQLite 路径当作 MySQL 配置，转换会返回空指针。
    registerDriver(DBType::MYSQL, [](const DBConfig& config) -> std::unique_ptr<IDatabase> {
        const auto* mysqlConfig = dynamic_cast<const MySQLConfig*>(&config);
        if (!mysqlConfig) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_FACTORY_ERROR);
        }
        return std::unique_ptr<IDatabase>(new MySQLDatabase(*mysqlConfig));
    });
    //2.SQLite 同样先检查配置类型。这里只登记创建方法，等业务层调用 connect() 才会打开数据库文件
    registerDriver(DBType::SQLITE, [](const DBConfig& config) -> std::unique_ptr<IDatabase> {
        const auto* sqliteConfig = dynamic_cast<const SQLiteConfig*>(&config);
        if (!sqliteConfig) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_FACTORY_ERROR);
        }
        return std::unique_ptr<IDatabase>(new SQLiteDatabase(*sqliteConfig));
    });
}

DatabaseFactory& DatabaseFactory::getInstance() {
    // 局部静态对象只在第一次访问时构造。即使多个线程同时进来，也只会登记一次内置驱动。
    static DatabaseFactory factory;
    return factory;
}

void DatabaseFactory::registerDriver(DBType type, const Creator& creator) {
    //1.拒绝空的创建函数，避免创建驱动时才发现没有可调用的构造逻辑
    if (!creator) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_FACTORY_ERROR);
    }
    //2.注册和查找共用一把锁。emplace 遇到相同类型会保留原来的创建函数，返回值的 second 为 false
    std::lock_guard<std::mutex> lock(_mutex);
    if (!_creators.emplace(type, creator).second) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_FACTORY_ERROR);
    }
}

std::unique_ptr<IDatabase> DatabaseFactory::createDatabase(DBType type, const DBConfig& config) const {
    //1.锁内按数据库类型找到创建函数，复制出来后就可以释放注册表的锁
    Creator creator;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        const auto found = _creators.find(type);
        if (found == _creators.end()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_UNSUPPORTED_DATABASE);
        }
        creator = found->second;
    }

    //2.执行创建函数时已经解锁。即使新驱动的构造过程再次访问工厂，也不会重复申请同一把锁
    // 创建成功只说明驱动对象已经就绪。地址是否可达、账号能否登录，要等调用 connect() 才能确认。
    auto database = creator(config);
    if (!database) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_FACTORY_ERROR);
    }
    return database;
}

std::vector<DBType> DatabaseFactory::getSupportedTypes() const {
    // 返回一份按类型排列的列表。其他线程随后注册新驱动，也不会改动调用方正在遍历的列表。
    std::lock_guard<std::mutex> lock(_mutex);
    std::vector<DBType> types;
    for (const auto& entry : _creators) {
        types.push_back(entry.first);
    }
    return types;
}

bool DatabaseFactory::isSupported(DBType type) const {
    // 与注册操作使用同一把锁，判断结果反映查询这一刻的注册状态。
    std::lock_guard<std::mutex> lock(_mutex);
    return _creators.count(type) != 0;
}

}  // namespace databaseService
