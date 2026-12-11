#include "databaseFactory.h"
#include "errorHandler.h"
#include "mysqlDatabase.h"
#include "sqliteDatabase.h"

namespace databaseService {

DatabaseFactory::DatabaseFactory() {
    //1.登记 MySQL 创建方式，先确认基类引用实际保存 MySQLConfig，再由驱动构造函数检查字段
    registerDriver(DBType::MYSQL, [](const DBConfig& config) -> std::unique_ptr<IDatabase> {
        const auto* mysqlConfig = dynamic_cast<const MySQLConfig*>(&config);
        if (!mysqlConfig) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_FACTORY_ERROR);
        }
        return std::unique_ptr<IDatabase>(new MySQLDatabase(*mysqlConfig));
    });
    //2.登记 SQLite 创建方式，配置种类不符立即上报工厂错误，构造成功仍不建立连接。
    registerDriver(DBType::SQLITE, [](const DBConfig& config) -> std::unique_ptr<IDatabase> {
        const auto* sqliteConfig = dynamic_cast<const SQLiteConfig*>(&config);
        if (!sqliteConfig) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_FACTORY_ERROR);
        }
        return std::unique_ptr<IDatabase>(new SQLiteDatabase(*sqliteConfig));
    });
}

DatabaseFactory& DatabaseFactory::getInstance() {
    // 函数内 static 首次调用时构造一次，C++ 运行时保证初始化过程不会被并发重复执行。
    static DatabaseFactory factory;
    return factory;
}

void DatabaseFactory::registerDriver(DBType type, const Creator& creator) {
    //1.拒绝空的创建函数，避免创建驱动时才发现没有可调用的构造逻辑
    if (!creator) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_FACTORY_ERROR);
    }
    //2.持锁检查并插入，emplace 不覆盖已有类型；插入失败说明重复注册。
    std::lock_guard<std::mutex> lock(_mutex);
    if (!_creators.emplace(type, creator).second) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_FACTORY_ERROR);
    }
}

std::unique_ptr<IDatabase> DatabaseFactory::createDatabase(DBType type, const DBConfig& config) const {
    //1.只在取创建函数时持锁，扩展驱动的构造过程可以继续访问工厂
    Creator creator;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        const auto found = _creators.find(type);
        if (found == _creators.end()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_UNSUPPORTED_DATABASE);
        }
        creator = found->second;
    }

    //2.由具体驱动检查其配置，创建成功不隐式连接数据库
    auto database = creator(config);
    if (!database) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_FACTORY_ERROR);
    }
    return database;
}

std::vector<DBType> DatabaseFactory::getSupportedTypes() const {
    // 持锁复制当前类型列表，返回后调用方无需继续持锁，也不会与后续注册共享容器。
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
