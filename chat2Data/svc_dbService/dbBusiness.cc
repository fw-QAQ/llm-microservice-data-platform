#include <algorithm>
#include <atomic>
#include <codecvt>
#include <cmath>
#include <exception>
#include <filesystem>
#include <limits>
#include <locale>
#include <set>
#include <utility>

#include <bite_scaffold/fdfs.h>
#include <bite_scaffold/log.h>
#include <bite_scaffold/rpc.h>
#include <brpc/controller.h>
#include <butil/files/file.h>
#include <butil/files/file_path.h>

#include "dbBusiness.h"
#include "dbDriver/databaseFactory.h"
#include "errorHandler.h"
#include "fileService.pb.h"
#include "userService.pb.h"
#include "utils.h"

namespace databaseService {
namespace {
constexpr int DEFAULT_PAGE_SIZE = 50;                   // 每页条数传 0 时，默认读取 50 行。
constexpr int MAX_PAGE_SIZE = 1000;                     // 分页和采样一次最多读取的行数。
constexpr int DEFAULT_SAMPLE_LIMIT = 10;                // 未指定采样数量时，默认向模型提供 10 行。
constexpr std::size_t MAX_IDENTIFIER_CHARACTERS = 64;  // 生成副表名和索引名时按字符计数，不能把一个汉字按多个字节计算。


// 一次请求可能连续执行建副表、复制数据、修改副表等多条 SQL。
// 让 ConnectionUse 在整个操作期间持有同一把锁，防止其他请求中途关闭连接或替换副表。
class ConnectionUse {
public:
    /**
     * @brief 锁定稳定的连接记录，检查后端可用性；默认 MySQL 连接仅在操作开始前允许重连。
     * @param connection 已登记记录，调用方保证非空；持锁期间不再从其他路径锁定同一记录。
     * @throws chat2Data::Chat2DataException 关闭或失效连接抛 DB_NOT_CONNECTED，重连失败保留驱动异常。
     */
    explicit ConnectionUse(const std::shared_ptr<ConnInfo>& connection)
        : _connection(connection), _lock(connection->_operationMutex) {
        //1.等上一个操作结束，再确认这条连接还能用
        // 拿到 shared_ptr 只保证记录还在。等待锁时，另一个请求可能已经关闭了数据库。
        if (_connection->_closed) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_NOT_CONNECTED);
        }

        //2.先探测数据库，只有共享的 Excel 连接允许在执行前重连
        // 普通连接断开时要通知调用方。若在写入后盲目重试，同一条数据可能被插入两次。
        if (!_connection->_database->testConnection()) {
            if (_connection->_connectionId != EXCEL_DEFAULT_CONN_ID || _connection->_type != DBType::MYSQL) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_NOT_CONNECTED);
            }
            _connection->_database->disconnect();
            _connection->_database->connect();
        }
        _connection->_lastActiveTime = std::chrono::steady_clock::now();
    }
    /** @brief 仍持有操作锁时记录完成时间，避免耗时请求刚结束就被误判为空闲。 */
    ~ConnectionUse() { _connection->_lastActiveTime = std::chrono::steady_clock::now(); }

private:
    std::shared_ptr<ConnInfo> _connection;  // 即使管理器移除了这条记录，当前操作结束前仍可访问它。
    std::unique_lock<std::mutex> _lock;  // 析构时先解锁，再释放对连接记录的引用。
};

/**
 * @brief 将需要放入协议 int32 的数量检查后转换，避免大量数据时静默截断。
 * @param value 行数或影响行数；超过 int32 上限时报错。
 * @return 可以完整表达的整数，超限抛 DB_UNSUPPORTED_VALUE。
 */
int checkedCount(std::uint64_t value) {
    if (value > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_UNSUPPORTED_VALUE);
    }
    return static_cast<int>(value);
}

/**
 * @brief 在连接关闭或创建失败后清理本次下载，保留同目录的其他数据库。
 * @param localPath 当前连接独占的 .db 文件路径，调用前须释放 SQLite 句柄。
 * @return 主文件及其日志均已删除或不存在时返回 true，文件系统出错时记录原因并返回 false。
 */
bool removeSQLiteFiles(const std::string& localPath) {
    bool success = true;
    // 各个连接共用下载目录。只删除当前 .db 和 SQLite 为它生成的回滚日志、预写日志及共享内存文件。
    // 某个文件删除失败时仍继续清理其余文件，最后由调用方决定是否保留记录供重试。
    for (const char* suffix : {"", "-journal", "-wal", "-shm"}) {
        const std::string path = localPath + suffix;
        std::error_code error;
        std::filesystem::remove(path, error);
        // 名称过长的附属文件无法在该目录中创建，主文件的删除错误仍需上报。
        if (*suffix != '\0' && error == std::errc::filename_too_long) {
            continue;
        }
        if (error) {
            ERR("清理 SQLite 文件失败: path={}, reason={}", path, error.message());
            success = false;
        }
    }
    return success;
}

}  // namespace

DBBusiness::DBBusiness(std::shared_ptr<DBConnMgr> connections, std::shared_ptr<biterpc::SvcChannels> channels,
    const MySQLConfig& defaultConfig, const std::string& sqliteDirectory,
    const std::string& fileService, const std::string& userService, int rpcTimeoutMs)
    : _connections(std::move(connections)), _channels(std::move(channels)), _defaultConfig(defaultConfig),
      _sqliteDirectory(sqliteDirectory.empty() ? DEFAULT_SQLITE_DIRECTORY : sqliteDirectory),
      _fileService(fileService), _userService(userService), _rpcTimeoutMs(rpcTimeoutMs) {
    if (!_connections || !_channels || _fileService.empty() || _userService.empty() || _rpcTimeoutMs <= 0) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
}

DBBusiness::~DBBusiness() {
    try {
        shutdown();
    } catch (const std::exception& error) {
        ERR("数据库业务退出清理未完成: reason={}", error.what());
    }
}

void DBBusiness::initializeDefaultConnection() {
    //1.检查和创建共用一把锁，避免两个请求都发现 excel_default 缺失，各自新建一条连接
    std::lock_guard<std::mutex> lock(_defaultMutex);
    if (_connections->getConnection(EXCEL_DEFAULT_CONN_ID)) {
        return;
    }

    //2.物理连接成功后才登记 excel_default，连接失败不留下可被其他请求使用的记录
    std::unique_ptr<IDatabase> database = DatabaseFactory::getInstance().createDatabase(DBType::MYSQL, _defaultConfig);
    database->connect();
    _connections->createConnection("", DBType::MYSQL, std::move(database), true);
}

void DBBusiness::startCleanup() {
    //1.在清理状态锁内检查线程，避免重复启动扫描任务
    std::lock_guard<std::mutex> lock(_cleanupMutex);
    if (_cleanupThread.joinable()) {
        return;
    }

    //2.每五分钟检查一次空闲连接。收到停止通知后立即结束等待，无需再等五分钟
    _cleanupStopped = false;
    _cleanupThread = std::thread([this] {
        std::unique_lock<std::mutex> waitLock(_cleanupMutex);
        while (!_cleanupCondition.wait_for(waitLock, std::chrono::seconds(MINUTE_5),
                                           [this] { return _cleanupStopped; })) {
            // 扫描可能要访问数据库或磁盘。先解锁，让 stopCleanup() 能及时写入停止标志。
            waitLock.unlock();
            cleanExpiredConnections();
            waitLock.lock();
        }
    });
}

void DBBusiness::stopCleanup() {
    //1.先设置停止标志，再通知正在等待下一轮扫描的线程
    {
        std::lock_guard<std::mutex> lock(_cleanupMutex);
        _cleanupStopped = true;
    }
    _cleanupCondition.notify_all();

    //2.释放状态锁后再等线程退出。扫描线程结束前也要取得这把锁，持锁等待会让双方互相等待
    if (_cleanupThread.joinable()) {
        _cleanupThread.join();
    }
}

void DBBusiness::shutdown() {
    //1.先停止后台扫描，避免停服回收与定时清理同时处理同一批连接
    stopCleanup();
    bool failed = false;

    //2.先取出所有连接，包括平时跳过的 excel_default。逐个等待当前请求结束，再回收资源
    const std::vector<std::shared_ptr<ConnInfo>> connections = _connections->getUserConnections();
    for (const std::shared_ptr<ConnInfo>& connection : connections) {
        std::lock_guard<std::mutex> lock(connection->_operationMutex);
        try {
            closeConnection(connection);
        } catch (const std::exception& error) {
            failed = true;
            connection->_database->disconnect();
            ERR("停服清理连接失败: connectionId={}, reason={}", connection->_connectionId, error.what());
        }
    }

    //3.单个连接失败不阻止其他连接回收，全部处理后统一报告清理失败
    if (failed) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_CLEANUP_ERROR);
    }
}

void DBBusiness::cleanExpiredConnections(std::chrono::steady_clock::time_point now) {
    //1.管理器返回的是扫描时可能过期的连接，从查找到关闭之间仍可能有新请求
    const std::vector<std::shared_ptr<ConnInfo>> expired = _connections->getExpiredConnections(now);
    for (const std::shared_ptr<ConnInfo>& connection : expired) {
        // 后台清理不等待正在执行的 SQL，忙碌的连接留到下一轮检查。
        std::unique_lock<std::mutex> lock(connection->_operationMutex, std::try_to_lock);
        // 在锁内重新核对空闲时间，避免误关扫描后刚用过的连接。
        // 已关闭但仍有本地路径，说明上次删文件没有完成，这次还要继续清理。
        if (!lock.owns_lock() || (connection->_closed && connection->_localPath.empty())
            || now - connection->_lastActiveTime <= std::chrono::seconds(HOUR_1)) {
            continue;
        }

        //2.沿用统一关闭流程；清理失败保留记录，后续扫描仍可重试
        try {
            closeConnection(connection);
            INF("清理空闲数据库连接: connectionId={}", connection->_connectionId);
        } catch (const std::exception& error) {
            WRN("空闲连接清理失败，保留记录供重试: connectionId={}, reason={}",
                connection->_connectionId, error.what());
        }
    }
}
std::string DBBusiness::resolveUserId(const std::string& sessionId, const std::string& requestId) const {
    //1.内部调用可以不带会话，此时返回空串，由调用入口决定是否需要提供用户 ID
    if (sessionId.empty()) {
        return "";
    }
    const std::shared_ptr<brpc::Channel> channel = _channels->getNode(_userService);
    if (!channel) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_RPC_ERROR);
    }

    //2.把会话交给用户服务校验。沿用本次请求 ID，方便对照两个服务的日志
    chat2Data::userService::IsSessionValidRequest request;
    request.set_request_id(requestId);
    request.set_session_id(sessionId);
    chat2Data::userService::IsSessionValidResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(_rpcTimeoutMs);
    controller.set_max_retry(0);
    chat2Data::userService::UserService_Stub stub(channel.get());
    stub.IsSessionValid(&controller, &request, &response, nullptr);

    //3.先检查 RPC 是否送达并取得响应，再区分用户服务报错和会话失效
    if (controller.Failed()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_RPC_ERROR);
    }
    if (response.error_code() != 0) {
        throw chat2Data::Chat2DataException(static_cast<chat2Data::ErrorCode>(response.error_code()));
    }
    if (!response.is_valid() || response.user_id().empty()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_SESSION_INVALID);
    }
    return response.user_id();
}

std::string DBBusiness::connectDatabase(const std::string& userId,
    const chat2Data::DatabaseService::DatabaseConfig& config, const std::string& sessionId,
    const std::string& requestId) {
    //1.普通连接需要登记所属用户。MySQL 使用请求中的地址和账号，SQLite 还要查询上传文件
    if (userId.empty()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    if (config.type() == chat2Data::DatabaseService::DATABASE_TYPE_MYSQL && config.has_mysql_config()) {
        // MySQL 直接使用请求配置建立物理连接，成功后登记用户归属并返回连接 ID。
        const chat2Data::DatabaseService::MySQLDatabaseConfig& input = config.mysql_config();
        MySQLConfig mysql;
        mysql._host = input.host();
        mysql._port = input.port() == 0 ? mysql._port : static_cast<unsigned int>(input.port());
        mysql._user = input.username();
        mysql._password = input.password();
        mysql._database = input.name();
        mysql._charset = input.charset().empty() ? "utf8mb4" : input.charset();
        std::unique_ptr<IDatabase> database = DatabaseFactory::getInstance().createDatabase(DBType::MYSQL, mysql);
        database->connect();
        return _connections->createConnection(userId, DBType::MYSQL, std::move(database));
    }
    if (config.type() != chat2Data::DatabaseService::DATABASE_TYPE_SQLITE || !config.has_sqlite_config()
        || config.sqlite_config().file_id().empty() || sessionId.empty()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }

    //2.SQLite 请求携带的是业务文件 ID，先向文件服务查询对应的 FastDFS ID 和原始文件名
    const std::shared_ptr<brpc::Channel> channel = _channels->getNode(_fileService);
    if (!channel) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_RPC_ERROR);
    }
    // 文件服务需要登录会话来核对文件归属，单凭业务文件 ID 不能确认调用者有权下载。
    chat2Data::fileService::GetSQLiteFileRequest request;
    request.set_request_id(requestId);
    request.set_session_id(sessionId);
    request.set_file_id(config.sqlite_config().file_id());
    chat2Data::fileService::GetSQLiteFileResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(_rpcTimeoutMs);
    controller.set_max_retry(0);
    chat2Data::fileService::FileService_Stub stub(channel.get());
    // 这个 RPC 只返回文件信息。数据库文件由下面的 download_to_file() 直接写入磁盘。
    stub.GetSQLiteFile(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_RPC_ERROR);
    }
    if (response.error_code() != 0) {
        throw chat2Data::Chat2DataException(static_cast<chat2Data::ErrorCode>(response.error_code()));
    }
    const std::string& fileName = response.result().file_name();
    const std::filesystem::path sourceFile(fileName);
    // 原文件名只能是单个文件名，防止异常的 RPC 结果改变下载目录。
    if (response.result().fdfsfileid().empty() || fileName.find_first_of("/\\") != std::string::npos
        || fileName.find('\0') != std::string::npos || !sourceFile.has_extension()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_RPC_ERROR);
    }

    //3.同一个文件可以同时建立多个连接，共用下载目录时要给每个连接分配独立文件
    std::error_code error;
    std::filesystem::create_directories(_sqliteDirectory, error);
    if (error) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_LOCAL_FILE_ERROR);
    }
    // 例如 sales.2026.db 会保存为 sales.2026_<UUID>.db，保留原名中间的点。
    const std::string localName = sourceFile.stem().string() + "_" + chat2Data::Utils::uuid() + ".db";
    const std::string localPath = (std::filesystem::path(_sqliteDirectory) / localName).string();
    // FLAG_CREATE 只允许新建。若碰巧重名，在下载前就退出，避免覆盖或误删已有文件。
    butil::File reserved(butil::FilePath(localPath), butil::File::FLAG_CREATE | butil::File::FLAG_WRITE);
    if (!reserved.IsValid()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_LOCAL_FILE_ERROR);
    }
    reserved.Close();
    try {
        //4.由 FastDFS 直接写入本地文件，再按请求的只读设置打开 SQLite
        if (!bitefdfs::FDFSClient::download_to_file(response.result().fdfsfileid(), localPath)) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_LOCAL_FILE_ERROR);
        }
        SQLiteConfig sqlite;
        sqlite._filePath = localPath;
        sqlite._readonly = config.sqlite_config().readonly();
        std::unique_ptr<IDatabase> database = DatabaseFactory::getInstance().createDatabase(DBType::SQLITE, sqlite);
        database->connect();
        // 按业务文件 ID 可以找出同一来源的全部连接，按 localPath 则只清理本次下载。
        return _connections->createConnection(userId, DBType::SQLITE, std::move(database), false,
            config.sqlite_config().file_id(), localPath);
    } catch (...) {
        // 连接尚未成功登记，定时扫描找不到这次下载。先清理残留文件，再向上抛出原始错误。
        removeSQLiteFiles(localPath);
        throw;
    }
}

std::shared_ptr<ConnInfo> DBBusiness::getConnection(const std::string& connectionId) {
    //1.默认 Excel 连接允许按需初始化，普通连接必须已经由连接接口登记
    if (connectionId.empty()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    if (connectionId == EXCEL_DEFAULT_CONN_ID && !_connections->getConnection(connectionId)) {
        initializeDefaultConnection();
    }

    //2.返回共享指针，保证调用方等待操作锁期间记录仍存在。连接是否已关闭还要在锁内判断
    const std::shared_ptr<ConnInfo> connection = _connections->getConnection(connectionId);
    if (!connection) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_CONNECTION_NOT_FOUND);
    }
    return connection;
}

void DBBusiness::checkOwner(const ConnInfo& connection, const std::string& userId) const {
    // 普通连接记录了创建者。excel_default 由多人共用，不能用连接的用户字段判断某张表归谁。
    // TODO 网页列出或读取共享表前，需通过文件服务校验文件归属和工作表映射，详见本目录 README。
    if (!userId.empty() && connection._connectionId != EXCEL_DEFAULT_CONN_ID && connection._userId != userId) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_ACCESS_DENIED);
    }
}

void DBBusiness::closeConnection(const std::shared_ptr<ConnInfo>& connection) {
    //1.调用方已持有当前连接的操作锁。先取出原表名，稍后用它们查找并删除对应的副表
    // 外层按连接 ID 查找，内层按原表名查找。例如用 student 可以找到副表 student_temp_123。
    // deleteBackup() 会从内层映射移除当前条目，直接边遍历边删除会让当前迭代器失效。
    std::vector<std::string> originals;
    {
        std::lock_guard<std::mutex> lock(_tempMutex);
        for (const std::pair<const std::string, TempTableBackup>& item : _tempTables[connection->_connectionId]) {
            originals.push_back(item.first);
        }
    }
    //2.到这里已经释放了映射锁。deleteBackup() 也要获取这把锁，持锁调用可能导致死锁
    // MySQL 副表通过 CREATE TABLE 创建，断开连接后仍存在。有副表待删时才需要重连。
    if (!originals.empty() && !connection->_database->isConnected() && connection->_type == DBType::MYSQL) {
        // 重连只为删除遗留副表，不重复执行用户之前提交的修改。
        connection->_database->connect();
    }
    // SQLite 若已断开，后面删除本地数据库文件时就会一并清除其中的副表。
    if (connection->_database->isConnected()) {
        for (const std::string& table : originals) {
            deleteBackup(*connection, table);
        }
    }

    //3.先标记关闭，再释放数据库句柄。已拿到连接记录、还在等锁的请求会看到 _closed 并停止操作
    connection->_closed = true;
    connection->_database->disconnect();
    // 文件删除失败时先抛出异常，保留连接记录和路径。下次清理仍能定位这个文件。
    if (!connection->_localPath.empty() && !removeSQLiteFiles(connection->_localPath)) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_LOCAL_FILE_ERROR);
    }

    //4.deleteBackup() 逐个移除了原表对应的条目，这里再移除外层的连接 ID 和管理器中的记录
    {
        std::lock_guard<std::mutex> lock(_tempMutex);
        _tempTables.erase(connection->_connectionId);
    }
    _connections->removeConnection(connection->_connectionId);
    INF("关闭数据库连接并清理资源: connectionId={}", connection->_connectionId);
}

void DBBusiness::disconnectDatabase(const std::string& connectionId, const std::string& userId) {
    //1.拒绝断开共享 Excel 连接；普通连接已不存在时视为断开完成，便于调用方重试
    if (connectionId.empty() || connectionId == EXCEL_DEFAULT_CONN_ID) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    const std::shared_ptr<ConnInfo> connection = _connections->getConnection(connectionId);
    if (!connection) {
        return;
    }

    //2.等当前操作结束后核对归属，再统一回收该连接的副表和 SQLite 下载文件
    std::lock_guard<std::mutex> lock(connection->_operationMutex);
    checkOwner(*connection, userId);
    closeConnection(connection);
}

void DBBusiness::disconnectFile(const std::string& userId, const std::string& fileId) {
    //1.按用户和业务文件 ID 获取关联连接，清理范围不包含其他用户或其他文件
    if (userId.empty() || fileId.empty()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    bool failed = false;
    const std::vector<std::shared_ptr<ConnInfo>> connections = _connections->getFileConnections(userId, fileId);

    //2.同一个文件可能打开多次，每个连接都有独立的本地文件。一个连接失败也要继续清理其他连接
    for (const std::shared_ptr<ConnInfo>& connection : connections) {
        std::lock_guard<std::mutex> lock(connection->_operationMutex);
        try {
            closeConnection(connection);
        } catch (const std::exception& error) {
            failed = true;
            ERR("清理 SQLite 文件关联连接失败: fileId={}, connectionId={}, reason={}",
                fileId, connection->_connectionId, error.what());
        }
    }

    //3.存在清理失败时通知文件服务保留删除流程的重试机会
    if (failed) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_CLEANUP_ERROR);
    }
}

std::vector<std::string> DBBusiness::listTables(const std::string& connectionId, const std::string& userId) {
    //1.锁定并检查连接，按数据库类型查询普通表，排除视图和 SQLite 系统表
    const std::shared_ptr<ConnInfo> connection = getConnection(connectionId);
    ConnectionUse use(connection);
    checkOwner(*connection, userId);

    const QueryResult result = connection->_database->executeQuery(connection->_type == DBType::MYSQL
        ? "SHOW FULL TABLES WHERE Table_type = 'BASE TABLE';"
        : "SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%' ORDER BY name;");

    //2.数据库会把副表也列出来。先从映射中取出当前连接的副表名，供下一步过滤
    std::set<std::string> temporary;
    {
        std::lock_guard<std::mutex> lock(_tempMutex);
        for (const std::pair<const std::string, TempTableBackup>& item : _tempTables[connectionId]) {
            temporary.insert(item.second._tempTable);
        }
    }

    //3.从后端表列表中排除已登记副本，返回供用户选择的原表
    std::vector<std::string> tables;
    for (const ResultRow& row : result._rows) {
        if (temporary.count(row.at(0).asString()) == 0) {
            tables.push_back(row.at(0).asString());
        }
    }
    return tables;
}

TableDataResult DBBusiness::getTableData(const std::string& connectionId, const std::string& tableName,
    int pageNumber, int pageSize, const std::string& userId, bool forceOriginal) {
    //1.补齐默认页码和每页条数，限制单次读取量，再锁定并检查连接归属
    pageNumber = pageNumber == 0 ? 1 : pageNumber;
    pageSize = pageSize == 0 ? DEFAULT_PAGE_SIZE : pageSize;
    if (pageNumber < 1 || pageSize < 1 || pageSize > MAX_PAGE_SIZE) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    // 统计总行数和读取当前页共用一次连接操作，防止同一连接上的其他请求中途更换副表。
    const std::shared_ptr<ConnInfo> connection = getConnection(connectionId);
    ConnectionUse use(connection);
    checkOwner(*connection, userId);

    //2.默认保留原表名。只有允许查看修改结果时，才按连接 ID 和原表名查找副表
    std::string targetTable = tableName;
    // 共享连接没有独立的连接所有者，缺少用户 ID 时无法判断副表属于谁。
    if (!forceOriginal && (connectionId != EXCEL_DEFAULT_CONN_ID || !userId.empty())) {
        std::lock_guard<std::mutex> lock(_tempMutex);
        // 外层按连接 ID 找到这次连接的所有副表。不同数据库里可能都有一张叫“商品”的表。
        const decltype(_tempTables)::const_iterator connectionTables = _tempTables.find(connectionId);
        if (connectionTables != _tempTables.end()) {
            // 内层用原表名找到对应的副表记录。共享连接里还要核对创建者，避免展示别人的修改。
            const std::map<std::string, TempTableBackup>::const_iterator backup =
                connectionTables->second.find(tableName);
            if (backup != connectionTables->second.end() && backup->second._userId == userId) {
                targetTable = backup->second._tempTable;
            }
        }
    }

    //3.用选好的表名统计总行数并读取当前页，避免按原表计算页数却展示副表的数据
    // 这里已经复制了表名并释放映射锁，慢查询不会挡住其他连接查找副表。当前连接仍由 use 锁住。
    const std::string table = connection->_database->quoteIdentifier(targetTable);
    const QueryResult count = connection->_database->executeQuery("SELECT COUNT(*) FROM " + table + ";");
    TableDataResult result;
    result._totalRows = checkedCount(static_cast<std::uint64_t>(count.getRow(0).at(0).asInt()));
    result._currentPage = pageNumber;
    result._pageSize = pageSize;
    result._totalPages = result._totalRows / pageSize + (result._totalRows % pageSize != 0 ? 1 : 0);

    //4.第 1 页从第 0 行开始。先用 64 位计算要跳过的行数，避免页码与每页条数相乘时溢出
    const std::int64_t offset = static_cast<std::int64_t>(pageNumber - 1) * pageSize;
    result._data = connection->_database->executePreparedQuery("SELECT * FROM " + table + " LIMIT ? OFFSET ?;",
        PreparedParams{PreparedParam(pageSize), PreparedParam(static_cast<long long>(offset))});
    return result;
}

std::string DBBusiness::readTableStruct(ConnInfo& connection, const std::string& tableName) {
    //1.MySQL 直接读取完整建表定义，保留列、主键、索引和约束信息
    if (connection._type == DBType::MYSQL) {
        const QueryResult result = connection._database->executeQuery(
            "SHOW CREATE TABLE " + connection._database->quoteIdentifier(tableName) + ";");
        return result.getRow(0).at(1).asString();
    }

    //2.SQLite 把建表语句保存在 sqlite_master 中。按表名取出原始定义，复制表时还会用到它
    connection._database->quoteIdentifier(tableName);
    const QueryResult result = connection._database->executePreparedQuery(
        "SELECT sql FROM sqlite_master WHERE type = 'table' AND name = ? COLLATE NOCASE;", {tableName});
    if (result._rows.empty() || result.getRow(0).at(0).isNull()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_QUERY_ERROR);
    }
    return result.getRow(0).at(0).asString();
}

std::string DBBusiness::getTableStruct(const std::string& connectionId, const std::string& tableName,
    const std::string& userId) {
    // 读取结构期间持有操作锁，避免同一连接上的修改或关闭打断元数据查询。
    const std::shared_ptr<ConnInfo> connection = getConnection(connectionId);
    ConnectionUse use(connection);
    checkOwner(*connection, userId);
    return readTableStruct(*connection, tableName);
}

std::string DBBusiness::getSampleData(const std::string& connectionId, const std::string& tableName,
    int limit, const std::string& userId) {
    //1.补齐默认采样数量并检查范围，再取得可供当前用户使用的连接
    limit = limit == 0 ? DEFAULT_SAMPLE_LIMIT : limit;
    if (limit < 1 || limit > MAX_PAGE_SIZE) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    const std::shared_ptr<ConnInfo> connection = getConnection(connectionId);
    ConnectionUse use(connection);
    checkOwner(*connection, userId);

    //2.按请求表名读取限定数量的数据，转成 JSON 时保留 NULL 和标量类型
    const QueryResult result = connection->_database->executePreparedQuery(
        "SELECT * FROM " + connection->_database->quoteIdentifier(tableName) + " LIMIT ?;", {limit});
    return result.toJson();
}

std::string DBBusiness::buildTempName(const std::string& original) const {
    //1.多个线程可能在同一微秒创建副表，取当前时间和上次编号加一中的较大值
    static std::atomic<long long> lastTimestamp(0);
    const long long now = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    long long previous = lastTimestamp.load();
    long long timestamp = 0;
    // 只有上次读到的值仍未改变时才能写入。若其他线程抢先写入，按更新后的 previous 再算一次。
    do {
        timestamp = std::max(now, previous + 1);
    } while (!lastTimestamp.compare_exchange_weak(previous, timestamp));

    //2.先给唯一后缀留出位置，再按字符截短原名。直接按字节裁剪可能把一个汉字切成两半
    const std::string suffix = "_temp_" + std::to_string(timestamp);
    std::wstring_convert<std::codecvt_utf8<char32_t>, char32_t> converter;
    std::u32string prefix = converter.from_bytes(original);
    if (prefix.size() + suffix.size() > MAX_IDENTIFIER_CHARACTERS) {
        prefix.resize(MAX_IDENTIFIER_CHARACTERS - suffix.size());
    }
    return converter.to_bytes(prefix) + suffix;
}

void DBBusiness::deleteBackup(ConnInfo& connection, const std::string& tableName) {
    //1.调用方传入原表名。先在当前连接下查出实际副表名，找不到说明没有登记需要清理的副表
    TempTableBackup backup;
    {
        std::lock_guard<std::mutex> lock(_tempMutex);
        const std::map<std::string, TempTableBackup>::const_iterator found =
            _tempTables[connection._connectionId].find(tableName);
        if (found == _tempTables[connection._connectionId].end()) {
            return;
        }
        backup = found->second;
    }

    //2.执行 DROP 时不占用所有连接共用的映射锁。删除成功后才移除记录，失败时仍能按原表名重试
    connection._database->executeUpdate("DROP TABLE IF EXISTS "
        + connection._database->quoteIdentifier(backup._tempTable) + ";");
    std::lock_guard<std::mutex> lock(_tempMutex);
    _tempTables[connection._connectionId].erase(tableName);
}

TempTableBackup DBBusiness::copyTable(ConnInfo& connection, const std::string& tableName,
    const std::string& userId) {
    //1.每次修改都从原表开始。例如上次把价格改成 80，本次复制的仍是原表中的价格
    connection._database->quoteIdentifier(tableName);
    deleteBackup(connection, tableName);
    TempTableBackup backup;
    backup._originalTable = tableName;
    backup._tempTable = buildTempName(tableName);
    backup._userId = userId;
    IDatabase& database = *connection._database;
    const std::string original = database.quoteIdentifier(tableName);
    const std::string temporary = database.quoteIdentifier(backup._tempTable);
    bool created = false;
    try {
        //2.按原表结构创建副表
        if (connection._type == DBType::MYSQL) {
            // MySQL 通过 LIKE 复制列定义和索引，数据在下一步写入。
            database.executeUpdate("CREATE TABLE " + temporary + " LIKE " + original + ";");
        } else {
            // SQLite 读取原建表语句，把表名改为副表名，保留主键和约束。
            std::string schema = readTableStruct(connection, tableName);
            if (schema.empty() || schema.back() != ';') {
                schema += ';';
            }
            const SQLStatement definition = SQLValidator::validate(schema, database.getSQLDialect());
            const std::string rewritten = SQLValidator::rewriteSQL(schema,
                {{tableName, temporary}, {definition._objectName, temporary}}, database.getSQLDialect());
            database.executeUpdate(rewritten);
        }
        created = true;

        //3.数据库会自行计算生成列的值，复制时只列出可以直接写入的列
        QueryResult columns;
        if (connection._type == DBType::MYSQL) {
            columns = database.executePreparedQuery(
                "SELECT COLUMN_NAME FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE()"
                " AND TABLE_NAME = ? AND GENERATION_EXPRESSION = '' ORDER BY ORDINAL_POSITION;", {tableName});
        } else {
            columns = database.executePreparedQuery(
                "SELECT name FROM pragma_table_xinfo(?) WHERE hidden = 0 ORDER BY cid;", {tableName});
        }
        // 插入和查询共用同一份列名清单，保证源列和目标列一一对应。
        std::string names;
        for (const ResultRow& row : columns._rows) {
            if (!names.empty()) {
                names += ", ";
            }
            names += database.quoteIdentifier(row.at(0).asString());
        }
        database.executeUpdate("INSERT INTO " + temporary + " (" + names + ") SELECT " + names
            + " FROM " + original + ";");

        //4.SQLite 的显式索引有独立的创建语句，需要逐个复制。跳过触发器，防止修改副表时连带写入其他表
        if (connection._type == DBType::SQLITE) {
            const QueryResult indexes = database.executePreparedQuery(
                "SELECT name, sql FROM sqlite_master WHERE type = 'index' AND tbl_name = ?"
                " COLLATE NOCASE AND sql IS NOT NULL;", {tableName});
            for (const ResultRow& row : indexes._rows) {
                const std::string indexName = buildTempName(row.at(0).asString());
                std::string sql = row.at(1).asString();
                if (sql.back() != ';') {
                    sql += ';';
                }
                database.executeUpdate(SQLValidator::rewriteSQL(sql, {{tableName, temporary}},
                    database.getSQLDialect(), database.quoteIdentifier(indexName)));
                // SQLite 要求库内索引名唯一。记下新旧名称，后续 DROP INDEX 才能找到副表上的索引。
                backup._indexes[row.at(0).asString()] = indexName;
            }
        }
        return backup;
    } catch (...) {
        //5.建表后复制数据或索引失败，先尝试删除未完成的副表。若删除也失败，登记表名供后续清理
        if (created) {
            try {
                database.executeUpdate("DROP TABLE IF EXISTS " + temporary + ";");
            } catch (const std::exception& error) {
                std::lock_guard<std::mutex> lock(_tempMutex);
                _tempTables[connection._connectionId][tableName] = backup;
                ERR("复制失败后删除副表失败: table={}, reason={}", backup._tempTable, error.what());
            }
        }
        throw;
    }
}

QueryResult DBBusiness::executeSQL(const std::string& connectionId, const std::string& sql,
    bool& isQuery, const std::string& userId) {
    //1.锁定连接并核对归属，使用当前数据库的 SQL 规则校验并区分查询和修改
    const std::shared_ptr<ConnInfo> connection = getConnection(connectionId);
    ConnectionUse use(connection);
    checkOwner(*connection, userId);
    IDatabase& database = *connection->_database;
    const SQLDialect dialect = database.getSQLDialect();
    const SQLStatement statement = SQLValidator::validate(sql, dialect);
    isQuery = SQLValidator::isReadOnly(statement._type);

    //2.查询沿用用户指定的表名。修改前先检查连接是否只读，并限制可创建的对象类型
    if (isQuery) {
        return database.executeQuery(statement._sql);
    }
    if (connection->_database->isReadOnly()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_READ_ONLY);
    }
    if ((statement._type == SQLType::CREATE && statement._objectType != "INDEX")
        || statement._objectType == "VIEW") {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
    }

    //3.只复制已经存在的表。例如把 A 改名为 B 时，B 是新名称，无需去数据库查找并复制 B
    std::vector<std::string> tables = statement._tables;
    if (!statement._renameTarget.empty()) {
        tables.erase(std::remove(tables.begin(), tables.end(), statement._renameTarget), tables.end());
    }
    std::string originalIndexName = statement._objectName;
    // SQLite DROP INDEX 只有索引名，先查出所属原表，后续仍在对应副本上删除索引。
    if (statement._type == SQLType::DROP && statement._objectType == "INDEX"
        && connection->_type == DBType::SQLITE) {
        const QueryResult index = database.executePreparedQuery(
            "SELECT tbl_name, name FROM sqlite_master WHERE type = 'index' AND name = ? COLLATE NOCASE;",
            {statement._objectName});
        if (index._rows.empty()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_QUERY_ERROR);
        }
        tables.push_back(index.getRow(0).at(0).asString());
        originalIndexName = index.getRow(0).at(1).asString();
    }
    if (tables.empty()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
    }

    //4.逐表创建副本，登记原表与副表的对应关系
    // replacements 告诉改写器把哪个原表名换成哪个副表名。backups 记录已建好的副表，失败时逐个清理。
    std::map<std::string, std::string> replacements;
    std::vector<TempTableBackup> backups;
    try {
        for (const std::string& table : tables) {
            TempTableBackup backup = copyTable(*connection, table, userId);
            replacements[table] = database.quoteIdentifier(backup._tempTable);
            backups.push_back(backup);
            std::lock_guard<std::mutex> lock(_tempMutex);
            _tempTables[connectionId][table] = backup;
        }
        std::string renamedCopy;
        if (!statement._renameTarget.empty()) {
            // 重命名也使用本服务生成的副表名，成功后再更新清理映射。
            database.quoteIdentifier(statement._renameTarget);
            renamedCopy = buildTempName(statement._renameTarget);
            replacements[statement._renameTarget] = database.quoteIdentifier(renamedCopy);
        }
        std::string indexReplacement;
        if (connection->_type == DBType::SQLITE && statement._objectType == "INDEX") {
            // SQLite 索引名在库内唯一，删除时查副本索引映射，新增时分配独立名称。
            if (statement._type == SQLType::DROP) {
                const std::map<std::string, std::string>::const_iterator found =
                    backups.front()._indexes.find(originalIndexName);
                if (found == backups.front()._indexes.end()) {
                    throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
                }
                indexReplacement = database.quoteIdentifier(found->second);
            } else {
                indexReplacement = database.quoteIdentifier(buildTempName(statement._objectName));
            }
        }

        //5.改写后重新解析 SQL，核对实际引用的每张表，防止漏改表名后把修改写回原表
        const std::string rewritten = SQLValidator::rewriteSQL(statement._sql, replacements, dialect,
            indexReplacement);
        const SQLStatement rewrittenStatement = SQLValidator::validate(rewritten, dialect);
        // 允许引用本次创建的副表，以及重命名后将使用的新副表名。
        std::set<std::string> allowed;
        for (const TempTableBackup& backup : backups) {
            allowed.insert(backup._tempTable);
        }
        if (!renamedCopy.empty()) {
            allowed.insert(renamedCopy);
        }
        // 逐个核对表名，仍引用原表或其他表时拒绝执行。
        for (const std::string& table : rewrittenStatement._tables) {
            if (allowed.count(table) == 0) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_ACCESS_DENIED);
            }
        }

        //6.检查通过才执行改写后的 SQL。MySQL 的建表等操作会隐式提交，失败时不能依赖事务回滚或盲目重放
        QueryResult result = database.executeUpdate(rewritten);

        //7.重命名后更新副表名，删表后移除记录，否则下次清理会按已经失效的表名查找
        if (!renamedCopy.empty()) {
            std::lock_guard<std::mutex> lock(_tempMutex);
            _tempTables[connectionId][statement._objectName]._tempTable = renamedCopy;
        }
        if (statement._type == SQLType::DROP && statement._objectType == "TABLE") {
            std::lock_guard<std::mutex> lock(_tempMutex);
            for (const TempTableBackup& backup : backups) {
                _tempTables[connectionId].erase(backup._originalTable);
            }
        }
        checkedCount(result._affectedRows);
        INF("完成副表修改: connectionId={}, tables={}", connectionId, backups.size());
        return result;
    } catch (...) {
        //8.失败保留原表，清理本次副本；清理失败保留映射，供断开或下一次修改继续回收
        for (const TempTableBackup& backup : backups) {
            try {
                deleteBackup(*connection, backup._originalTable);
            } catch (const std::exception& error) {
                ERR("SQL 失败后清理副表失败: table={}, reason={}", backup._tempTable, error.what());
            }
        }
        throw;
    }
}

int DBBusiness::importExcelData(const std::string& connectionId, const std::string& tableName,
    const chat2Data::excelParseService::WorksheetData& worksheet, const std::string& userId) {
    //1.核对工作表声明的行列数与实际数据，允许没有行列的空工作表
    if ((worksheet.columns_size() == 0 && worksheet.rows_size() != 0)
        || worksheet.total_cols() != worksheet.columns_size()
        || worksheet.total_rows() != worksheet.rows_size()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    const std::shared_ptr<ConnInfo> connection = getConnection(connectionId);
    ConnectionUse use(connection);
    checkOwner(*connection, userId);
    if (connection->_database->isReadOnly()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_READ_ONLY);
    }

    //2.列定义用于建表，列名清单用于插入。两者沿用工作表顺序，让每个单元格都能写入对应的列
    IDatabase& database = *connection->_database;
    const std::string table = database.quoteIdentifier(tableName);
    std::set<std::string> names;
    std::string definitions;
    std::string columns;
    for (const chat2Data::excelParseService::ProtoColumnInfo& column : worksheet.columns()) {
        // 仅在检查重名时统一英文字母大小写，建表仍使用原列名。
        std::string normalized = column.name();
        std::transform(normalized.begin(), normalized.end(), normalized.begin(), [](unsigned char value) {
            return value >= 'A' && value <= 'Z' ? static_cast<char>(value + ('a' - 'A')) : static_cast<char>(value);
        });
        if (!names.insert(normalized).second) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
        }
        const std::string name = database.quoteIdentifier(column.name());
        const std::string type = column.type();
        if (type != "TEXT" && type != "BIGINT" && type != "DOUBLE" && type != "BOOLEAN" && type != "DATE") {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
        }
        definitions += ", " + name + " " + type;
        if (!columns.empty()) {
            columns += ", ";
        }
        columns += name;
    }

    //3.系统主键由数据库分配。若工作表已有 id 列，就依次尝试 __row_id、__row_id1，保留用户原列
    std::string primaryKey = "id";
    for (int suffix = 0; names.count(primaryKey) != 0; ++suffix) {
        primaryKey = "__row_id" + (suffix == 0 ? std::string() : std::to_string(suffix));
    }
    std::string create = "CREATE TABLE " + table + " (" + database.quoteIdentifier(primaryKey)
        + (connection->_type == DBType::MYSQL ? " BIGINT AUTO_INCREMENT PRIMARY KEY" : " INTEGER PRIMARY KEY")
        + definitions + ")";
    if (connection->_type == DBType::MYSQL) {
        create += " ENGINE=InnoDB DEFAULT CHARSET=utf8mb4";
    }
    // 建表成功后才进入下面的异常清理范围。若同名表已存在，建表失败时绝不能把已有表删掉。
    database.executeUpdate(create + ";");

    //4.每批最多插入 100 行，所有批次共用一个事务。后面的批次失败时，前面的写入也能一起回滚
    bool committed = false;
    try {
        // MySQL 建表会隐式提交，这里的事务只覆盖各批数据的写入。
        database.beginTransaction();
        constexpr int BATCH_SIZE = 100;
        for (int begin = 0; begin < worksheet.rows_size(); begin += BATCH_SIZE) {
            const int end = std::min(begin + BATCH_SIZE, worksheet.rows_size());
            // 插入时省略自增主键。按行、列顺序为每个占位符准备对应的参数值。
            std::string insert = "INSERT INTO " + table + " (" + columns + ") VALUES ";
            PreparedParams parameters;
            for (int rowIndex = begin; rowIndex < end; ++rowIndex) {
                const chat2Data::excelParseService::RowData& row = worksheet.rows(rowIndex);
                if (row.cells_size() != worksheet.columns_size()) {
                    throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
                }
                insert += rowIndex == begin ? "(" : ", (";
                // 逐列转换单元格，空单元格绑定为 NULL。
                for (int column = 0; column < row.cells_size(); ++column) {
                    insert += column == 0 ? "?" : ", ?";
                    const chat2Data::excelParseService::ProtoCellData& cell = row.cells(column);
                    // 例如 12abc 的前两位能转成整数，但还剩 abc。要求转换消耗全部字节，避免把错误数据写成 12。
                    std::size_t consumed = 0;
                    if (cell.type() == "Empty") {
                        parameters.emplace_back(nullptr);
                    } else if (cell.type() == "Integer") {
                        long long value = 0;
                        try {
                            value = std::stoll(cell.value(), &consumed);
                        } catch (const std::exception&) {
                            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
                        }
                        if (consumed != cell.value().size()) {
                            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
                        }
                        parameters.emplace_back(value);
                    } else if (cell.type() == "Float") {
                        double value = 0.0;
                        try {
                            value = std::stod(cell.value(), &consumed);
                        } catch (const std::exception&) {
                            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
                        }
                        if (consumed != cell.value().size() || !std::isfinite(value)) {
                            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
                        }
                        parameters.emplace_back(value);
                    } else if (cell.type() == "Boolean") {
                        if (cell.value() != "true" && cell.value() != "false"
                            && cell.value() != "1" && cell.value() != "0") {
                            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
                        }
                        parameters.emplace_back(cell.value() == "true" || cell.value() == "1");
                    } else if (cell.type() == "String") {
                        const std::string columnType = worksheet.columns(column).type();
                        if (columnType == "BOOLEAN") {
                            // 解析器也会将文本 yes/no 等推断为 BOOLEAN，不能直接把该文本绑定到 MySQL 整数列。
                            std::string value = SQLValidator::trim(cell.value());
                            std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character) {
                                return character >= 'A' && character <= 'Z'
                                    ? static_cast<char>(character + ('a' - 'A')) : static_cast<char>(character);
                            });
                            const bool positive = value == "true" || value == "1" || value == "t"
                                || value == "yes" || value == "y";
                            const bool negative = value == "false" || value == "0" || value == "f"
                                || value == "no" || value == "n";
                            if (!positive && !negative) {
                                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
                            }
                            parameters.emplace_back(positive);
                        } else {
                            parameters.emplace_back(cell.value());
                        }
                    } else {
                        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
                    }
                }
                insert += ")";
            }
            // 本批所有行准备完成后，由驱动绑定参数并执行一次插入。
            database.executePreparedUpdate(insert + ";", parameters);
        }

        //5.全部批次完成后统一提交，提交成功才记录导入完成并返回实际行数
        database.commit();
        committed = true;
        INF("导入工作表完成: connectionId={}, table={}, rows={}", connectionId, tableName, worksheet.rows_size());
        return worksheet.rows_size();
    } catch (...) {
        //6.回滚只撤销事务中的插入。表是在事务开始前创建的，未提交时还要单独删除这张新表
        if (!committed) {
            try {
                database.rollback();
                database.executeUpdate("DROP TABLE IF EXISTS " + table + ";");
            } catch (const std::exception& error) {
                ERR("导入失败后回收新表失败: table={}, reason={}", tableName, error.what());
            }
        }
        throw;
    }
}

chat2Data::DatabaseService::DropTableExcelResult DBBusiness::dropTableExcel(const std::string& connectionId,
    const std::vector<std::string>& tableNames, const std::string& userId) {
    //1.锁定连接并检查归属和可写状态，整个删除过程与本连接的其他操作串行执行
    const std::shared_ptr<ConnInfo> connection = getConnection(connectionId);
    ConnectionUse use(connection);
    checkOwner(*connection, userId);
    if (connection->_database->isReadOnly()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_READ_ONLY);
    }
    chat2Data::DatabaseService::DropTableExcelResult result;
    std::set<std::string> handled;

    //2.文件删除会同时清理原表和副表。重复表名只处理一次，单张表失败不影响其余表
    for (const std::string& table : tableNames) {
        if (!handled.insert(table).second) {
            continue;
        }
        try {
            const std::string name = connection->_database->quoteIdentifier(table);
            deleteBackup(*connection, table);
            connection->_database->executeUpdate("DROP TABLE IF EXISTS " + name + ";");
            result.add_dropped_tables(table);
        } catch (const std::exception& error) {
            result.add_failed_tables(table);
            ERR("删除工作表失败: connectionId={}, table={}, reason={}", connectionId, table, error.what());
        }
    }

    //3.按逐项结果汇总成功数量，同时保留失败表名供调用方报告或重试
    result.set_dropped_count(result.dropped_tables_size());
    return result;
}

std::vector<std::string> DBBusiness::getConnTempTables(const std::string& connectionId, const std::string& userId) {
    //1.先探测连接并检查归属，连接不可用时明确报错，不用空副本列表代替失败
    const std::shared_ptr<ConnInfo> connection = getConnection(connectionId);
    ConnectionUse use(connection);
    checkOwner(*connection, userId);
    std::vector<std::string> tables;

    //2.查询共享 Excel 连接时，若请求指定了用户，只返回该用户的副表
    std::lock_guard<std::mutex> lock(_tempMutex);
    for (const std::pair<const std::string, TempTableBackup>& item : _tempTables[connectionId]) {
        if (userId.empty() || connectionId != EXCEL_DEFAULT_CONN_ID || item.second._userId == userId) {
            tables.push_back(item.second._tempTable);
        }
    }
    return tables;
}

void DBBusiness::deleteUserAllConn(const std::string& userId) {
    if (userId.empty()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    //1.用户退出按用户清理普通连接，各连接的关闭路径统一回收 SQLite 下载文件
    bool failed = false;
    const std::vector<std::shared_ptr<ConnInfo>> connections = _connections->getUserConnections(userId);
    for (const std::shared_ptr<ConnInfo>& connection : connections) {
        try {
            disconnectDatabase(connection->_connectionId, userId);
        } catch (const std::exception& error) {
            failed = true;
            ERR("退出清理连接失败: userId={}, connectionId={}, reason={}", userId, connection->_connectionId,
                error.what());
        }
    }
    //2.其他用户还在使用 excel_default。只移除当前用户的副表，保留共享连接和原始工作表
    const std::shared_ptr<ConnInfo> excel = _connections->getConnection(EXCEL_DEFAULT_CONN_ID);
    if (excel) {
        std::lock_guard<std::mutex> operation(excel->_operationMutex);
        std::vector<std::string> originals;
        {
            std::lock_guard<std::mutex> lock(_tempMutex);
            for (const std::pair<const std::string, TempTableBackup>& item : _tempTables[EXCEL_DEFAULT_CONN_ID]) {
                if (item.second._userId == userId) {
                    originals.push_back(item.first);
                }
            }
        }
        // 先取得待清理表名快照，再释放映射锁执行 SQL，避免长时间阻塞其他连接访问映射。
        for (const std::string& table : originals) {
            try {
                deleteBackup(*excel, table);
            } catch (const std::exception& error) {
                failed = true;
                ERR("退出清理 Excel 副表失败: userId={}, table={}, reason={}", userId, table, error.what());
            }
        }
    }

    //3.全部连接和副本处理完后统一报告失败，让退出流程能够保留会话并再次尝试清理
    if (failed) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_CLEANUP_ERROR);
    }
}

}  // namespace databaseService
