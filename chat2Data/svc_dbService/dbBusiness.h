#pragma once

#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "dbConnMgr.h"
#include "dbService.pb.h"

namespace biterpc { class SvcChannels; }

namespace databaseService {

// 分页结果同时保存当前页内容和整张表的统计信息，供页面显示总页数和翻页位置。
struct TableDataResult {
    QueryResult _data;  // 当前页的类型化列和行数据。
    int _totalRows = 0;  // 原表或明确指定表的总行数。
    int _currentPage = 1;  // 从 1 开始的页码。
    int _totalPages = 0;  // 空表为 0 页。
    int _pageSize = 50;  // 每页行数，最大 1000。
};

// 每个连接只记录一张原表最近一次修改生成的副表。再次修改会从原表重新复制。
struct TempTableBackup {
    std::string _originalTable;  // 查询和每次重新复制的原始数据表。
    std::string _tempTable;  // 只允许本连接管理和清理的物理副表。
    std::string _userId;  // Excel 共享连接中副本所属用户，内部无会话调用时为空。
    std::map<std::string, std::string> _indexes;  // SQLite 原索引名到副表索引名的映射。
};

// 负责建立和回收连接、导入工作表、查询数据，以及把修改限制在副表中。
// 用户服务确认身份，文件服务核对 SQLite 文件归属，数据库服务下载并打开本地文件。
class DBBusiness {
public:
    /**
     * @brief 保存业务依赖和默认 Excel MySQL 配置，不在构造中启动线程。
     * @param sqliteDirectory SQLite 下载根目录，空字符串使用 svc_dbService/build/sqlite。
     * @param rpcTimeoutMs 依赖 RPC 超时，单位毫秒，写请求不自动重试。
     * @throws chat2Data::Chat2DataException 依赖或业务限制无效时抛 DB_INVALID_ARGUMENT。
     */
    DBBusiness(std::shared_ptr<DBConnMgr> connections, std::shared_ptr<biterpc::SvcChannels> channels,
               const MySQLConfig& defaultConfig, const std::string& sqliteDirectory = "",
               const std::string& fileService = "FileService", const std::string& userService = "userService",
               int rpcTimeoutMs = 30000);
    /** @brief 停止清理线程并回收连接；析构中失败只记录日志，不传播异常。 */
    ~DBBusiness();
    /** @brief 在监听前建立默认 Excel 连接，重复调用安全；工厂连接异常原样传播。 */
    void initializeDefaultConnection();
    /** @brief 启动每五分钟执行一次的空闲扫描；重复调用不会增加线程。 */
    void startCleanup();
    /** @brief 唤醒并回收清理线程，可重复调用；不得在清理线程自身调用。 */
    void stopCleanup();
    /** @brief 停止扫描并清理所有连接和下载文件，部分失败继续清理其他连接后抛 DB_CLEANUP_ERROR。 */
    void shutdown();
    /** @brief 按空闲时间筛选普通连接，超过一小时才清理。失败时保留记录，后续扫描可重试。 */
    void cleanExpiredConnections(
        std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
    /**
     * @brief 复用用户服务解析登录会话；空会话保留给已验证身份的内部服务调用。
     * @return 会话所属用户 ID；空会话返回空串。
     * @throws chat2Data::Chat2DataException 无效会话抛 DB_SESSION_INVALID，通信故障抛 DB_RPC_ERROR。
     */
    std::string resolveUserId(const std::string& sessionId, const std::string& requestId) const;
    /** @brief 建立连接并返回连接 ID。SQLite 先向文件服务查原名和存储 ID，再从 FastDFS 直接下载。 */
    std::string connectDatabase(const std::string& userId,
        const chat2Data::DatabaseService::DatabaseConfig& config, const std::string& sessionId,
        const std::string& requestId);
    /** @brief 断开指定普通连接并清理副表和下载文件；已不存在视为已完成，拒绝断开默认连接。 */
    void disconnectDatabase(const std::string& connectionId, const std::string& userId = "");
    /** @brief 文件服务删除 SQLite 源文件前，按用户和业务文件 ID 关闭该文件的全部连接。 */
    void disconnectFile(const std::string& userId, const std::string& fileId);
    /** @brief 返回当前库中非系统且非已登记副本的表名，空库正常返回空列表。 */
    std::vector<std::string> listTables(const std::string& connectionId, const std::string& userId = "");
    /**
     * @brief 分页查看原始数据或本次修改后的数据，调用方只需提供原表名。
     * @param connectionId 当前数据库连接 ID。
     * @param tableName 请求查看的表名，按原表名查找对应的副表。
     * @param pageNumber 页码从 1 开始，传 0 时取第 1 页。
     * @param pageSize 每页行数，传 0 时取 50，最多 1000 行。
     * @param userId 用于检查普通连接归属和匹配副表创建者，共享连接缺少用户 ID 时不自动选副表。
     * @param forceOriginal 为 true 时直接查指定的表，为 false 时优先查当前用户的副表，找不到则查原表。
     * @return 所选表的分页信息、列信息和当前页数据。
     * @throws chat2Data::Chat2DataException 分页参数无效、连接不可用、无权使用连接或查询失败。
     */
    TableDataResult getTableData(const std::string& connectionId, const std::string& tableName,
        int pageNumber, int pageSize, const std::string& userId = "", bool forceOriginal = true);
    /**
     * @brief 查询使用 SQL 指定的表。每次修改先重新复制原表，再对副表执行，禁止 AI 自行建表。
     * @param isQuery 输出本次操作类型，true 表示查询，false 表示修改。
     * @throws chat2Data::Chat2DataException 参数、权限、SQL、复制和后端故障分别抛对应数据库错误。
     */
    QueryResult executeSQL(const std::string& connectionId, const std::string& sql,
                          bool& isQuery, const std::string& userId = "");
    /** @brief 返回目标原表的建表定义，包含主键和约束；不存在或读取失败抛数据库异常。 */
    std::string getTableStruct(const std::string& connectionId, const std::string& tableName,
                               const std::string& userId = "");
    /** @brief 返回原表采样 JSON，limit 为 0 时取 10 条，范围 1 至 1000；NULL 保持 JSON null。 */
    std::string getSampleData(const std::string& connectionId, const std::string& tableName, int limit,
                              const std::string& userId = "");
    /** @brief 创建独立自增主键和业务列，每批最多 100 行绑定写入；同名表报错，失败补偿本次新表。 */
    int importExcelData(const std::string& connectionId, const std::string& tableName,
        const chat2Data::excelParseService::WorksheetData& worksheet, const std::string& userId = "");
    /** @brief 逐项删除工作表原表及副本，返回成功和失败列表；不删除连接或其他业务表。 */
    chat2Data::DatabaseService::DropTableExcelResult dropTableExcel(const std::string& connectionId,
        const std::vector<std::string>& tableNames, const std::string& userId = "");
    /** @brief 返回本连接登记的副表；Excel 共享连接携带用户 ID 时仅返回该用户的副本。 */
    std::vector<std::string> getConnTempTables(const std::string& connectionId, const std::string& userId = "");
    /** @brief 退出登录时清理用户普通连接及其 Excel 副本，保留原始工作表和共享连接。 */
    void deleteUserAllConn(const std::string& userId);

private:
    /** @brief 找到连接；默认连接未登记时建立，普通连接不存在抛 DB_CONNECTION_NOT_FOUND。 */
    std::shared_ptr<ConnInfo> getConnection(const std::string& connectionId);
    /** @brief 持有连接操作锁时核对用户；此处跳过共享连接，无法判断工作表归属。 */
    void checkOwner(const ConnInfo& connection, const std::string& userId) const;
    /** @brief 调用方须持有连接操作锁。先清理副表，再关闭驱动，最后回收下载文件和连接记录。 */
    void closeConnection(const std::shared_ptr<ConnInfo>& connection);
    /** @brief 在操作锁内返回原表建表定义，SQLite 读取 sqlite_master，MySQL 使用 SHOW CREATE TABLE。 */
    std::string readTableStruct(ConnInfo& connection, const std::string& tableName);
    /** @brief 在操作锁内复制列、数据及必要索引，返回尚未写入共享映射的副本记录。 */
    TempTableBackup copyTable(ConnInfo& connection, const std::string& tableName, const std::string& userId);
    /** @brief 删除指定原表的已登记副本，删除成功后才移除映射；调用方持有连接操作锁。 */
    void deleteBackup(ConnInfo& connection, const std::string& tableName);
    /** @brief 生成带递增时间戳的副本或索引名，按 UTF-8 字符截短前缀以满足 64 字符限制。 */
    std::string buildTempName(const std::string& original) const;

    std::shared_ptr<DBConnMgr> _connections;  // 按连接 ID 查找驱动及所属用户，多个请求共用这个管理器。
    std::shared_ptr<biterpc::SvcChannels> _channels;  // 文件和用户服务的发现信道。
    MySQLConfig _defaultConfig;  // Excel 默认 MySQL 连接配置，不写入日志。
    std::string _sqliteDirectory;  // 只存放本服务下载文件的根目录。
    std::string _fileService;  // 文件服务注册名。
    std::string _userService;  // 用户服务注册名。
    int _rpcTimeoutMs;  // 依赖调用超时，单位毫秒。
    std::mutex _defaultMutex;  // 防止默认连接缺失时并发重复创建。
    std::mutex _tempMutex;  // 保护所有连接的副表映射。执行 SQL 前释放，避免慢查询阻塞其他连接查表名。
    std::map<std::string, std::map<std::string, TempTableBackup>> _tempTables;  // 外层按连接 ID 查找，内层按原表名查副表。
    std::mutex _cleanupMutex;  // 保护扫描线程的停止条件。
    std::condition_variable _cleanupCondition;  // 停服时立即唤醒五分钟等待。
    bool _cleanupStopped = true;  // true 表示扫描线程应结束，false 表示继续扫描。
    std::thread _cleanupThread;  // 由业务对象启动和回收的扫描线程。
};

}  // namespace databaseService
