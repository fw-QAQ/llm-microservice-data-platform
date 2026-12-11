#pragma once

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include "database.h"

namespace databaseService {

/**
 * @brief 保存数据库类型与创建函数的对应关系，供业务层按配置创建 MySQL 或 SQLite 驱动。
 * @note 注册和查找过程有锁保护；创建出的驱动仍由调用方独占，工厂不管理连接池或自动建立连接。
 */
class DatabaseFactory {
public:
    // 创建函数接收配置基类引用，返回调用方独占的驱动；具体函数负责确认配置的实际类型。
    using Creator = std::function<std::unique_ptr<IDatabase>(const DBConfig&)>;

    /** @brief 获取进程内共用的工厂。 @return 首次调用时完成内置驱动注册，后续返回同一工厂引用。 */
    static DatabaseFactory& getInstance();
    /**
     * @brief 注册一种数据库及其创建方式，已有注册保持不变。
     * @param type 要注册的数据库类型。
     * @param creator 非空创建函数，构造出的驱动由调用方独占。
     * @throws chat2Data::Chat2DataException 创建函数为空或该类型已注册时抛 DB_FACTORY_ERROR。
     */
    void registerDriver(DBType type, const Creator& creator);
    /**
     * @brief 选择对应创建函数，构造一个尚未连接数据库的驱动。
     * @param type 已注册的数据库类型。
     * @param config 与 type 对应的配置，内置类型分别要求 MySQLConfig 或 SQLiteConfig。
     * @return 非空独占指针，调用方随后调用 connect 建立连接。
     * @throws chat2Data::Chat2DataException 未注册抛 DB_UNSUPPORTED_DATABASE，类型不符或空结果抛 DB_FACTORY_ERROR，
     *         配置无效由具体驱动抛 DB_INVALID_ARGUMENT；自定义创建函数的异常继续向上传递。
     */
    std::unique_ptr<IDatabase> createDatabase(DBType type, const DBConfig& config) const;
    /** @brief 获取当前可创建的数据库类型。 @return 按枚举值排序的类型列表副本，不随后续注册自动变化。 */
    std::vector<DBType> getSupportedTypes() const;
    /** @brief 判断是否已注册类型。 @param type 待查询类型。 @return 已注册为 true，否则为 false。 */
    bool isSupported(DBType type) const;
    DatabaseFactory(const DatabaseFactory&) = delete;
    DatabaseFactory& operator=(const DatabaseFactory&) = delete;

private:
    /** @brief 注册 MySQL 和 SQLite 的创建函数，构造工厂时不建立任何数据库连接。 */
    DatabaseFactory();
    mutable std::mutex _mutex;  // 保护注册表的读写；实际调用创建函数前释放锁，允许创建过程中再次访问工厂。
    std::map<DBType, Creator> _creators;  // 键为数据库类型，值为对应创建函数；同一类型只允许注册一次。
};

}  // namespace databaseService
