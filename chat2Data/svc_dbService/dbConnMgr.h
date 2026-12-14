#pragma once

#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "dbDriver/database.h"

namespace databaseService {

constexpr int HOUR_1 = 60 * 60;
constexpr int MINUTE_5 = 5 * 60;
constexpr const char* EXCEL_DEFAULT_CONN_ID = "excel_default";

// 一条记录对应一个连接。多个请求可以同时拿到记录，但使用或关闭驱动前必须取得操作锁。
struct ConnInfo {
    std::string _connectionId;  // 普通连接使用项目 UUID，Excel 连接使用固定 ID。
    std::unique_ptr<IDatabase> _database;  // 本记录独占的物理连接。
    DBType _type = DBType::MYSQL;  // MYSQL 或 SQLITE，用于选择元数据和复制语法。
    std::string _userId;  // 普通连接所属用户，默认连接不属于某个用户。
    std::chrono::system_clock::time_point _createTime;  // 创建时间，供记录和诊断使用。
    std::chrono::steady_clock::time_point _lastActiveTime;  // 最近一次活动时间，用于计算空闲时长。
    std::string _fileId;  // SQLite 来源业务文件 ID，MySQL 为空。
    std::string _localPath;  // 当前 SQLite 连接独占的下载文件，关闭后删除。
    bool _closed = false;  // true 禁止新操作，即使还有文件待清理。false 允许继续检查驱动状态。
    std::mutex _operationMutex;  // 保护驱动、活跃时间、关闭状态及该连接的整个业务操作。
};

// 按 ID 登记和查找连接。集合锁保护查找和增删，每条记录的操作锁单独保护数据库操作。
class DBConnMgr {
public:
    /** @brief 接管已连接的驱动并返回连接 ID。defaultConnection 为 true 时只允许登记一个 excel_default。 */
    std::string createConnection(const std::string& userId, DBType type, std::unique_ptr<IDatabase> database,
                                 bool defaultConnection = false, const std::string& fileId = "",
                                 const std::string& localPath = "");
    /** @brief 查找连接记录；未登记返回 nullptr，后端状态由持有操作锁的业务层检查。 */
    std::shared_ptr<ConnInfo> getConnection(const std::string& connectionId) const;
    /** @brief 移除已关闭的记录，不执行网络或文件操作；默认连接也仅由服务停止流程调用此方法移除。 */
    void removeConnection(const std::string& connectionId);
    /** @brief 返回某用户的普通连接快照；userId 为空返回全部连接，供服务停止时统一回收。 */
    std::vector<std::shared_ptr<ConnInfo>> getUserConnections(const std::string& userId = "") const;
    /** @brief 查找该用户从同一个业务文件打开的全部连接，供删除文件前逐个回收本地副本。 */
    std::vector<std::shared_ptr<ConnInfo>> getFileConnections(const std::string& userId,
                                                            const std::string& fileId) const;
    /**
     * @brief 返回可能需要清理的普通连接，跳过正在执行请求的连接和共享 Excel 连接。
     * @param now 供定时扫描或测试使用的单调时间，业务清理前仍须在操作锁内再次检查。
     */
    std::vector<std::shared_ptr<ConnInfo>> getExpiredConnections(
        std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) const;

private:
    mutable std::mutex _mutex;  // 只保护下面的连接索引。
    std::unordered_map<std::string, std::shared_ptr<ConnInfo>> _connections;  // ID 到稳定连接记录的映射。
};

}  // namespace databaseService
