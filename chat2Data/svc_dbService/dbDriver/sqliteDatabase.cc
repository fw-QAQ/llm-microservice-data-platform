#include <limits>
#include <utility>

#include <bite_scaffold/log.h>
#include <sqlite3.h>

#include "errorHandler.h"
#include "sqlValidator.h"
#include "sqliteDatabase.h"

namespace databaseService {
namespace {

constexpr int BUSY_TIMEOUT_MILLISECONDS = 5000;  // 等待其他连接释放数据库锁的最长时间，单位毫秒。

// 独占一次预编译操作的语句句柄，正常返回或抛异常时自动释放，禁止复制以免重复清理。
class SQLiteStatement {
public:
    /** @brief 创建空的语句管理对象，随后由 sqlite3_prepare_v2 写入句柄。 */
    SQLiteStatement() = default;
    /** @brief 释放已有语句及其占用的资源，所属连接在此期间须保持有效。 */
    ~SQLiteStatement() {
        if (_handle) {
            sqlite3_finalize(_handle);
        }
    }
    SQLiteStatement(const SQLiteStatement&) = delete;
    SQLiteStatement& operator=(const SQLiteStatement&) = delete;
    sqlite3_stmt* _handle = nullptr;  // 由 sqlite3_prepare_v2 写入，此对象独占。
};

}  // namespace

// 将项目保存的参数类型转换为 SQLite 参数绑定调用，只负责绑定，不执行 SQL。
class SQLiteDatabase::ParamBinder {
public:
    /**
     * @brief 核对参数数量，再按 SQLite 从 1 开始的参数位置逐个绑定。
     * @param statement 已编译的有效语句，调用方保证绑定及随后执行期间不释放。
     * @param params 按参数位置排列的项目值，字符串由 SQLite 在绑定时复制保存。
     * @throws chat2Data::Chat2DataException 参数数量不符、字符串过长或任一绑定失败时抛 DB_BIND_ERROR。
     */
    static void bind(sqlite3_stmt* statement, const PreparedParams& params) {
        //1.编译后的参数位置数必须与值列表一致，避免漏绑定或把值绑定到错误的位置
        if (static_cast<std::size_t>(sqlite3_bind_parameter_count(statement)) != params.size()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_BIND_ERROR);
        }
        //2.项目列表下标从 0 开始，SQLite 参数位置从 1 开始；按原始类型选择绑定接口。
        for (std::size_t index = 0; index < params.size(); ++index) {
            const auto& param = params[index];
            const int position = static_cast<int>(index + 1);
            int status = SQLITE_OK;
            switch (param.getType()) {
                case ParamType::NULL_VALUE: status = sqlite3_bind_null(statement, position); break;
                case ParamType::INT: status = sqlite3_bind_int64(statement, position, param.asInt()); break;
                case ParamType::DOUBLE: status = sqlite3_bind_double(statement, position, param.asDouble()); break;
                case ParamType::BOOL: status = sqlite3_bind_int(statement, position, param.asBool() ? 1 : 0); break;
                case ParamType::STRING: {
                    const std::string value = param.asString();
                    if (value.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
                        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_BIND_ERROR);
                    }
                    // SQLITE_TRANSIENT 要求 SQLite 复制指定字节数，局部字符串销毁后仍可执行，内部空字符被保留。
                    status = sqlite3_bind_text(statement, position, value.data(), static_cast<int>(value.size()),
                                               SQLITE_TRANSIENT);
                    break;
                }
            }
            //3.每次绑定都必须返回 SQLITE_OK；失败时记录参数位置并终止，不向后执行部分绑定的语句。
            if (status != SQLITE_OK) {
                ERR("SQLite参数绑定失败: position={}, code={}", position, status);
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_BIND_ERROR);
            }
        }
    }
};

// 读取 SQLite 语句的列信息并执行到结束，将数据复制到与语句句柄无关的项目结果中。
class SQLiteDatabase::ResultReader {
public:
    /**
     * @brief 执行已完成参数绑定的语句，保存列信息并完整读取每一行。
     * @param statement 已编译且已绑定的有效语句，当前调用开始前尚未逐行读取。
     * @return 独立保存全部数据的结果，成功标记和影响行数由外层 execute 在完整处理后设置。
     * @throws chat2Data::Chat2DataException 列信息或执行读取失败抛 DB_QUERY_ERROR，二进制值抛 DB_UNSUPPORTED_VALUE。
     */
    static QueryResult read(sqlite3_stmt* statement) {
        //1.先读取列，零行查询也能够返回完整表头
        QueryResult result;
        const int count = sqlite3_column_count(statement);
        for (int index = 0; index < count; ++index) {
            const char* name = sqlite3_column_name(statement, index);
            const char* type = sqlite3_column_decltype(statement, index);
            if (!name) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_QUERY_ERROR);
            }
            result._columnNames.emplace_back(name);
            result._columnTypes.emplace_back(type && *type ? type : "UNKNOWN");
        }

        //2.step 返回 SQLITE_ROW 就读取一行，按各单元格实际类型保存，SQL NULL 与空串分别处理
        int status = SQLITE_OK;
        while ((status = sqlite3_step(statement)) == SQLITE_ROW) {
            ResultRow row;
            for (int index = 0; index < count; ++index) {
                switch (sqlite3_column_type(statement, index)) {
                    case SQLITE_NULL: row.emplace_back(nullptr); break;
                    case SQLITE_INTEGER: row.emplace_back(sqlite3_column_int64(statement, index)); break;
                    case SQLITE_FLOAT: row.emplace_back(sqlite3_column_double(statement, index)); break;
                    case SQLITE_TEXT: {
                        const auto* value = sqlite3_column_text(statement, index);
                        // 文本地址由语句管理，下一次 step 可能改变内容，因此立即按 column_bytes 的字节数复制。
                        const int length = sqlite3_column_bytes(statement, index);
                        if (!value) {
                            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_QUERY_ERROR);
                        }
                        row.emplace_back(std::string(reinterpret_cast<const char*>(value), length));
                        break;
                    }
                    default:
                        // 当前结果类型不包含二进制数据，遇到 BLOB 直接上报，避免误转成普通文本。
                        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_UNSUPPORTED_VALUE);
                }
            }
            result._rows.push_back(std::move(row));
        }
        //3.只有 SQLITE_DONE 表示完整结束，其他状态统一上报，不返回已经读到的部分行。
        if (status != SQLITE_DONE) {
            ERR("SQLite执行或读取失败: code={}", status);
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_QUERY_ERROR);
        }
        return result;
    }
};

SQLiteDatabase::SQLiteDatabase(const SQLiteConfig& config) : _config(config) {
    if (!_config.validConfig()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
}

SQLiteDatabase::~SQLiteDatabase() { disconnect(); }

void SQLiteDatabase::connect() {
    if (_connected) {
        return;
    }
    //1.读写打开文件或内存数据库，允许新建文件并启用 SQLite 连接互斥；实例仍由单个调用方使用
    const int status = sqlite3_open_v2(_config._filePath.c_str(), &_connection,
                                     SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr);
    if (status != SQLITE_OK) {
        disconnect();
        ERR("SQLite连接失败: code={}", status);
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_CONNECTION_ERROR);
    }
    //2.启用详细错误码、锁等待和外键约束，关闭把双引号内容兼作字符串的兼容规则，与校验器保持一致。
    if (sqlite3_extended_result_codes(_connection, 1) != SQLITE_OK
        || sqlite3_busy_timeout(_connection, BUSY_TIMEOUT_MILLISECONDS) != SQLITE_OK
        || sqlite3_db_config(_connection, SQLITE_DBCONFIG_ENABLE_FKEY, 1, nullptr) != SQLITE_OK
        || sqlite3_db_config(_connection, SQLITE_DBCONFIG_DQS_DML, 0, nullptr) != SQLITE_OK
        || sqlite3_db_config(_connection, SQLITE_DBCONFIG_DQS_DDL, 0, nullptr) != SQLITE_OK) {
        disconnect();
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_CONNECTION_ERROR);
    }
    //3.先设置已打开标记供探测方法使用，再实际读取数据库结构；探测失败同样关闭句柄。
    _connected = true;
    if (!testConnection()) {
        ERR("SQLite数据库文件不可用: code={}", sqlite3_extended_errcode(_connection));
        disconnect();
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_CONNECTION_ERROR);
    }
    INF("{}", "SQLite连接建立完成");
}

void SQLiteDatabase::disconnect() noexcept {
    //1.只关闭已有句柄，close_v2 释放连接并放弃未提交事务，失败只记录日志
    if (_connection) {
        // close_v2 会回滚未提交事务；语句均为局部资源，不向调用者泄露句柄。
        const int status = sqlite3_close_v2(_connection);
        if (status != SQLITE_OK) {
            ERR("SQLite关闭连接失败: code={}", status);
        }
        _connection = nullptr;
    }
    //2.清除本地状态，重复调用不再次关闭已释放的句柄。
    _connected = false;
}

bool SQLiteDatabase::isConnected() const noexcept { return _connected; }

bool SQLiteDatabase::testConnection() {
    //1.没有成功打开连接时不调用数据库接口，直接报告不可用
    if (!_connected) {
        return false;
    }
    SQLiteStatement statement;
    //2.实际读取保存表结构的 sqlite_schema；prepare 返回 SQLITE_OK 且 step 返回一行才表示探测成功。
    // 长度 -1 表示读取到结尾空字符；使用局部语句确保失败时也释放资源，单独 SELECT 1 无法检查文件头。
    return sqlite3_prepare_v2(_connection, "SELECT count(*) FROM sqlite_schema;", -1,
                             &statement._handle, nullptr) == SQLITE_OK
        && sqlite3_step(statement._handle) == SQLITE_ROW;
}

QueryResult SQLiteDatabase::executeQuery(const std::string& sql) { return execute(sql, PreparedParams(), true); }
QueryResult SQLiteDatabase::executeUpdate(const std::string& sql) { return execute(sql, PreparedParams(), false); }

QueryResult SQLiteDatabase::executePreparedQuery(const std::string& sql, const PreparedParams& params) {
    return execute(sql, params, true);
}

QueryResult SQLiteDatabase::executePreparedUpdate(const std::string& sql, const PreparedParams& params) {
    return execute(sql, params, false);
}

QueryResult SQLiteDatabase::execute(const std::string& sql, const PreparedParams& params, bool query) {
    //1.检查状态及 SQL 类别，复制表和用户权限由业务层负责
    if (!_connected) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_NOT_CONNECTED);
    }
    SQLDialect dialect;
    dialect._type = DBType::SQLITE;
    dialect._backslashEscapes = false;
    const auto operation = SQLValidator::validate(sql, dialect);
    if (SQLValidator::isReadOnly(operation._type) != query
        || operation._sql.size() >= static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
    }

    //2.prepare 只编译第一条 SQL，tail 指向未消费的文本，继续检查尾部为空且查询语句不会修改数据库
    SQLiteStatement statement;
    const char* tail = nullptr;
    const int status = sqlite3_prepare_v2(_connection, operation._sql.c_str(),
        static_cast<int>(operation._sql.size() + 1), &statement._handle, &tail);
    if (status != SQLITE_OK || !statement._handle) {
        ERR("SQLite预编译失败: code={}", status);
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_PREPARE_ERROR);
    }
    if (!tail || !SQLValidator::trim(tail).empty() || (query && !sqlite3_stmt_readonly(statement._handle))) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
    }

    //3.绑定数据并执行到结束，RETURNING 返回的修改结果也完整读取；失败时局部语句自动释放
    ParamBinder::bind(statement._handle, params);
    QueryResult result = ResultReader::read(statement._handle);
    if (!query && (operation._type == SQLType::INSERT || operation._type == SQLType::UPDATE
        || operation._type == SQLType::DELETE || operation._type == SQLType::REPLACE)) {
        result._affectedRows = static_cast<std::uint64_t>(sqlite3_changes64(_connection));
    }
    //4.影响行数只用于数据修改，全部处理成功后才标记成功，按值交付独立的结果对象。
    result._success = true;
    DBG("SQLite语句执行完成: query={}, rows={}, affectedRows={}", query, result.getRowCount(), result._affectedRows);
    return result;
}

void SQLiteDatabase::beginTransaction() {
    //1.确认连接可用；get_autocommit 为 0 表示已有事务，当前不允许嵌套开启
    if (!_connected) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_NOT_CONNECTED);
    }
    if (!sqlite3_get_autocommit(_connection)) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_TRANSACTION_ERROR);
    }
    //2.通过 SQLite 库执行固定的 BEGIN，不需要结果回调；返回 SQLITE_OK 才表示事务开启成功。
    const int status = sqlite3_exec(_connection, "BEGIN;", nullptr, nullptr, nullptr);
    if (status != SQLITE_OK) {
        ERR("SQLite开启事务失败: code={}", status);
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_TRANSACTION_ERROR);
    }
    DBG("{}", "SQLite事务已开启");
}

void SQLiteDatabase::commit() {
    //1.确认已连接且存在事务，get_autocommit 非零表示当前没有待提交事务
    if (!_connected) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_NOT_CONNECTED);
    }
    if (sqlite3_get_autocommit(_connection)) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_TRANSACTION_ERROR);
    }
    //2.执行固定的 COMMIT，失败时保留 SQLite 的实际状态，由调用方决定重试提交或回滚。
    const int status = sqlite3_exec(_connection, "COMMIT;", nullptr, nullptr, nullptr);
    if (status != SQLITE_OK) {
        ERR("SQLite提交事务失败: code={}", status);
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_TRANSACTION_ERROR);
    }
    INF("{}", "SQLite事务提交完成");
}

void SQLiteDatabase::rollback() {
    //1.确认已连接；当前无事务就直接返回，允许异常清理重复调用
    if (!_connected) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_NOT_CONNECTED);
    }
    if (sqlite3_get_autocommit(_connection)) {
        return;
    }
    //2.执行固定的 ROLLBACK，只有返回 SQLITE_OK 才记录回滚成功，不自行改写后端事务状态。
    const int status = sqlite3_exec(_connection, "ROLLBACK;", nullptr, nullptr, nullptr);
    if (status != SQLITE_OK) {
        ERR("SQLite回滚事务失败: code={}", status);
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_TRANSACTION_ERROR);
    }
    INF("{}", "SQLite事务已回滚");
}

std::string SQLiteDatabase::quoteIdentifier(const std::string& name) const {
    if (!SQLValidator::isValidColumnName(name)) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    return '"' + name + '"';
}

}  // namespace databaseService
