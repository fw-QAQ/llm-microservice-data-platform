#include <cmath>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include <bite_scaffold/log.h>
#include <mysql/errmsg.h>
#include <mysql/mysql.h>
#include <mysql/mysqld_error.h>

#include "errorHandler.h"
#include "mysqlDatabase.h"

namespace databaseService {
namespace {

constexpr std::size_t INITIAL_RESULT_BUFFER_BYTES = 256;  // 预编译查询每列的初始缓冲区字节数，较长字段按实际长度扩容。
constexpr unsigned int MYSQL_BINARY_CHARSET_NUMBER = 63;  // MySQL 协议中的 binary 字符集编号。

// 管理本驱动层共用的 MySQL 客户端库环境，多个连接共用一次初始化，静态对象销毁时统一结束。
class MySQLRuntime {
public:
    /** @brief 初始化全局客户端环境，mysql_library_init 返回非零时抛 DB_CONNECTION_ERROR。 */
    MySQLRuntime() {
        if (mysql_library_init(0, nullptr, nullptr) != 0) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_CONNECTION_ERROR);
        }
    }
    /** @brief 在静态对象销毁时释放本驱动层创建的全局客户端环境。 */
    ~MySQLRuntime() { mysql_library_end(); }
    MySQLRuntime(const MySQLRuntime&) = delete;
    MySQLRuntime& operator=(const MySQLRuntime&) = delete;
};

// 管理当前线程的 MySQL 客户端环境，线程退出时清理，避免每次连接都重复初始化同一线程。
class MySQLThread {
public:
    /** @brief 先确保全局环境可用，再初始化当前线程；失败时抛 DB_CONNECTION_ERROR。 */
    MySQLThread() {
        // 函数内静态初始化受 C++ 运行时保护，本驱动层共用同一份客户端环境。
        static MySQLRuntime runtime;
        if (mysql_thread_init() != 0) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_CONNECTION_ERROR);
        }
    }
    /** @brief 清理当前线程的客户端环境，不关闭其他线程或驱动的连接。 */
    ~MySQLThread() { mysql_thread_end(); }
    MySQLThread(const MySQLThread&) = delete;
    MySQLThread& operator=(const MySQLThread&) = delete;
};

/** @brief 确保当前线程可调用 MySQL 客户端接口；每个线程首次调用初始化，失败抛 DB_CONNECTION_ERROR。 */
void prepareThread() {
    // thread_local 让同一线程复用此对象；线程结束时自动执行 MySQLThread 的析构函数。
    static thread_local MySQLThread thread;
}

// 独占一次预编译操作的原生语句句柄，正常返回或抛异常时都自动关闭，禁止复制避免重复释放。
class MySQLStatement {
public:
    /** @brief 为已连接的 connection 创建预编译语句，创建失败抛 DB_PREPARE_ERROR。 */
    explicit MySQLStatement(MYSQL* connection) : _handle(mysql_stmt_init(connection)) {
        if (!_handle) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_PREPARE_ERROR);
        }
    }
    /** @brief 释放语句及其关联结果，所属连接须存活到此清理结束。 */
    ~MySQLStatement() { mysql_stmt_close(_handle); }
    MySQLStatement(const MySQLStatement&) = delete;
    MySQLStatement& operator=(const MySQLStatement&) = delete;
    MYSQL_STMT* _handle;  // 当前语句独占句柄，先于连接释放。
};

// 独占普通查询结果或预编译列信息，离开当前作用域时自动释放，返回给业务层的数据另行复制保存。
class MySQLResult {
public:
    /** @brief 接管 handle 的释放责任，允许 nullptr，由调用位置区分无结果与读取失败。 */
    explicit MySQLResult(MYSQL_RES* handle) : _handle(handle) {}
    /** @brief 句柄非空时调用 mysql_free_result 释放，不向外抛异常。 */
    ~MySQLResult() {
        if (_handle) {
            mysql_free_result(_handle);
        }
    }
    MySQLResult(const MySQLResult&) = delete;
    MySQLResult& operator=(const MySQLResult&) = delete;
    MYSQL_RES* _handle;  // 普通结果或预编译元数据，均由 mysql_free_result 释放。
};

/**
 * @brief 将 MySQL 列类型编号转换为结果中的类型说明文本，供列信息展示及 JSON 输出使用。
 * @param type MySQL 列信息给出的原生类型编号。
 * @return 对应的 SQL 类型名称，未列出的类型返回 UNKNOWN；具体单元格是否支持由 readCell 另行检查。
 */
std::string fieldType(enum_field_types type) {
    switch (type) {
        case MYSQL_TYPE_TINY: return "TINYINT";
        case MYSQL_TYPE_SHORT: return "SMALLINT";
        case MYSQL_TYPE_INT24: return "MEDIUMINT";
        case MYSQL_TYPE_LONG: return "INT";
        case MYSQL_TYPE_LONGLONG: return "BIGINT";
        case MYSQL_TYPE_FLOAT: return "FLOAT";
        case MYSQL_TYPE_DOUBLE: return "DOUBLE";
        case MYSQL_TYPE_DECIMAL:
        case MYSQL_TYPE_NEWDECIMAL: return "DECIMAL";
        case MYSQL_TYPE_DATE: return "DATE";
        case MYSQL_TYPE_TIME: return "TIME";
        case MYSQL_TYPE_DATETIME: return "DATETIME";
        case MYSQL_TYPE_TIMESTAMP: return "TIMESTAMP";
        case MYSQL_TYPE_YEAR: return "YEAR";
        case MYSQL_TYPE_STRING: return "CHAR";
        case MYSQL_TYPE_VAR_STRING:
        case MYSQL_TYPE_VARCHAR: return "VARCHAR";
        case MYSQL_TYPE_BLOB:
        case MYSQL_TYPE_TINY_BLOB:
        case MYSQL_TYPE_MEDIUM_BLOB:
        case MYSQL_TYPE_LONG_BLOB: return "TEXT";
        case MYSQL_TYPE_JSON: return "JSON";
        case MYSQL_TYPE_NULL: return "NULL";
        default: return "UNKNOWN";
    }
}

/**
 * @brief 把原生结果中的列名和列类型复制到项目结果，普通查询和预编译查询共用。
 * @param metadata 非空的原生结果或预编译列信息，调用方保证读取期间有效。
 * @param result 输出对象，按列顺序向列名和类型列表追加数据。
 */
void fillColumns(MYSQL_RES* metadata, QueryResult& result) {
    //1.取得列数量和借用的列信息数组，指针由 metadata 管理，此处不释放。
    const unsigned int count = mysql_num_fields(metadata);
    const MYSQL_FIELD* fields = mysql_fetch_fields(metadata);
    //2.按显式名称长度复制，结果在 metadata 释放后仍可独立使用。
    for (unsigned int index = 0; index < count; ++index) {
        result._columnNames.emplace_back(fields[index].name, fields[index].name_length);//给出名称的起始地址以及名称的字节长度
        result._columnTypes.push_back(fieldType(fields[index].type));//直接给出查询的结果当前列的类型名称
    }
}

/**
 * @brief 将一个 MySQL 单元格转换为项目保存的值，供普通和预编译查询统一使用。
 * @param field 该列的原生类型、无符号标记和字符集等信息。
 * @param data 当前单元格的数据地址，nullptr 表示 SQL NULL，空串由非空地址与零长度表示。
 * @param length 数据的实际字节数，不依赖结尾空字符，调用方保证该范围可读。
 * @return 独立保存的 NULL、整数、浮点数或字符串；DECIMAL 和超出有符号范围的无符号整数保存为字符串。
 * @throws chat2Data::Chat2DataException 不支持的二进制类型、数值内容无效或转换越界时抛 DB_UNSUPPORTED_VALUE。
 */
PreparedParam readCell(const MYSQL_FIELD& field, const char* data, unsigned long length) {
    //1.先区分 SQL NULL 和有效数据，再按字节长度复制，保留字符串中的空字符。
    if (!data) {
        return PreparedParam(nullptr);
    }
    const std::string value(data, length);
    //2.按列类型转换整数或浮点数，要求全部字节均已解析；DECIMAL 保留文本以避免精度损失。
    try {
        std::size_t consumed = 0;
        switch (field.type) {
            case MYSQL_TYPE_TINY:
            case MYSQL_TYPE_SHORT:
            case MYSQL_TYPE_INT24:
            case MYSQL_TYPE_LONG:
            case MYSQL_TYPE_LONGLONG:
            case MYSQL_TYPE_YEAR:
                if ((field.flags & UNSIGNED_FLAG) != 0) {
                    const auto number = std::stoull(value, &consumed);
                    if (consumed == value.size()) {
                        if (number > static_cast<unsigned long long>(std::numeric_limits<std::int64_t>::max())) {
                            return PreparedParam(value);
                        }
                        return PreparedParam(number);
                    }
                } else {
                    const auto number = std::stoll(value, &consumed);
                    if (consumed == value.size()) {
                        return PreparedParam(number);
                    }
                }
                break;
            case MYSQL_TYPE_FLOAT:
            case MYSQL_TYPE_DOUBLE: {
                const double number = std::stod(value, &consumed);
                if (consumed == value.size() && std::isfinite(number)) {
                    return PreparedParam(number);
                }
                break;
            }
            case MYSQL_TYPE_BIT:
            case MYSQL_TYPE_GEOMETRY:
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_UNSUPPORTED_VALUE);
            default:
                // 字符集编号 63 配合二进制列类型表示原始字节，当前不把它伪装成可输出的文本。
                if (field.charsetnr == MYSQL_BINARY_CHARSET_NUMBER
                    && (field.type == MYSQL_TYPE_BLOB || field.type == MYSQL_TYPE_TINY_BLOB
                    || field.type == MYSQL_TYPE_MEDIUM_BLOB || field.type == MYSQL_TYPE_LONG_BLOB
                    || field.type == MYSQL_TYPE_STRING || field.type == MYSQL_TYPE_VAR_STRING)) {
                    throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_UNSUPPORTED_VALUE);
                }
                return PreparedParam(value);
        }
    } catch (const std::invalid_argument&) {
        //3.把标准数值转换异常统一转换为项目异常，调用方不会收到部分行数据。
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_UNSUPPORTED_VALUE);
    } catch (const std::out_of_range&) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_UNSUPPORTED_VALUE);
    }
    throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_UNSUPPORTED_VALUE);
}

}  // namespace

// 同时保存参数数据和 MYSQL_BIND 指向这些数据的地址，确保绑定与执行期间地址一直有效。
class MySQLDatabase::ParamBinder {
public:
    /**
     * @brief 为全部参数分配稳定存储，再填写传给 MySQL 的绑定信息。
     * @param params 按占位符位置排列的值，当前对象复制保存所需的数据。
     * @throws chat2Data::Chat2DataException 字符串长度超出客户端接口范围时抛 DB_BIND_ERROR。
     * @throws std::bad_alloc 缓冲区或字符串分配失败时继续向上传递，已经分配的标记数组会释放。
     */
    explicit ParamBinder(const PreparedParams& params)
        : _bindings(params.size()), _integers(params.size()), _doubles(params.size()),
          _strings(params.size()), _lengths(params.size()), _flags(new bool[params.size() * 2]()) {
        try {
            //1.构造时已一次分配全部存储，先为每个参数设置长度地址和独立的 NULL 标记地址
            for (std::size_t index = 0; index < params.size(); ++index) {
                MYSQL_BIND& binding = _bindings[index];
                const PreparedParam& param = params[index];
                binding.is_null = &_flags[params.size() + index];
                binding.length = &_lengths[index];
                //2.按参数类型复制数据并绑定其地址，字符串使用字节长度，布尔值与 NULL 标记分别存储。
                switch (param.getType()) {
                    case ParamType::NULL_VALUE:
                        binding.buffer_type = MYSQL_TYPE_NULL;
                        *binding.is_null = true;
                        break;
                    case ParamType::INT:
                        _integers[index] = param.asInt();
                        binding.buffer_type = MYSQL_TYPE_LONGLONG;
                        binding.buffer = &_integers[index];
                        break;
                    case ParamType::DOUBLE:
                        _doubles[index] = param.asDouble();
                        binding.buffer_type = MYSQL_TYPE_DOUBLE;
                        binding.buffer = &_doubles[index];
                        break;
                    case ParamType::BOOL:
                        _flags[index] = param.asBool();
                        binding.buffer_type = MYSQL_TYPE_TINY;
                        binding.buffer = &_flags[index];
                        break;
                    case ParamType::STRING:
                        _strings[index] = param.asString();
                        if (_strings[index].size() > std::numeric_limits<unsigned long>::max()) {
                            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_BIND_ERROR);
                        }
                        _lengths[index] = static_cast<unsigned long>(_strings[index].size());
                        binding.buffer_type = MYSQL_TYPE_STRING;
                        binding.buffer = _strings[index].data();
                        binding.buffer_length = _lengths[index];
                        break;
                }
            }
        } catch (...) {
            //3.构造失败不会调用本类析构函数，必须在这里释放原始数组，再原样抛出异常。
            delete[] _flags;
            throw;
        }
    }

    /** @brief 释放当前对象独占的布尔值和 NULL 标记数组，绑定信息不得在对象销毁后继续使用。 */
    ~ParamBinder() { delete[] _flags; }
    ParamBinder(const ParamBinder&) = delete;
    ParamBinder& operator=(const ParamBinder&) = delete;

    /** @brief 借出供 mysql_stmt_bind_param 使用的绑定数组。 @return 当前对象存活且存储未变动期间有效的地址。 */
    MYSQL_BIND* get() { return _bindings.data(); }

private:
    std::vector<MYSQL_BIND> _bindings;  // 按参数位置排列的绑定信息，初始清零，各指针指向下面的同下标存储。
    std::vector<long long> _integers;  // 每个位置的整数存储，仅 INT 类型的位置有效。
    std::vector<double> _doubles;  // 每个位置的浮点存储，仅 DOUBLE 类型的位置有效。
    std::vector<std::string> _strings;  // 每个位置的字符串存储，完成执行前不移动，以保持绑定地址有效。
    std::vector<unsigned long> _lengths;  // 各参数字符串的实际字节数，供客户端读取完整内容。
    bool* _flags = nullptr;  // 独占数组，前半区存 BOOL 值，后半区 true 表示 NULL；构造失败或析构时 delete[]。
};

// 管理预编译查询的逐列接收缓冲区，遇到较长字段扩容补读，最终结果复制到独立的 QueryResult。
class MySQLDatabase::ResultBinder {
public:
    /**
     * @brief 根据列数量创建初始缓冲区和每列的长度、NULL、截断状态地址。
     * @param metadata 非空的原生列信息，只借用，外层 MySQLResult 必须存活到整个读取结束。
     */
    explicit ResultBinder(MYSQL_RES* metadata)
        : _metadata(metadata), _bindings(mysql_num_fields(metadata)), _buffers(_bindings.size()),
          _lengths(_bindings.size()), _flags(new bool[_bindings.size() * 2]()) {
        //1.每列先准备固定大小的文本缓冲区，再把绑定指针指向各自稳定的长度和状态存储。
        for (std::size_t index = 0; index < _bindings.size(); ++index) {
            _buffers[index].resize(INITIAL_RESULT_BUFFER_BYTES);
            auto& binding = _bindings[index];
            binding.buffer_type = MYSQL_TYPE_STRING;
            binding.buffer = _buffers[index].data();
            binding.buffer_length = static_cast<unsigned long>(_buffers[index].size());
            binding.length = &_lengths[index];
            binding.is_null = &_flags[index];
            binding.error = &_flags[_bindings.size() + index];
        }
    }

    /**
     * @brief 从已执行的预编译语句读完所有行，并按列类型转换为项目结果。
     * @param statement 已执行且具有列信息的语句，调用方保证读取期间连接和语句有效。
     * @return 独立保存列信息和全部数据的结果；_success 由外层 execute 在全部处理完成后设置。
     * @throws chat2Data::Chat2DataException 绑定失败抛 DB_BIND_ERROR，读取失败抛 DB_QUERY_ERROR，
     *         不支持的单元格由 readCell 抛 DB_UNSUPPORTED_VALUE。
     */
    QueryResult read(MYSQL_STMT* statement) {
        //1.先保存列信息，再统一绑定文本缓冲区，后续由 readCell 根据原生列类型转换数据
        QueryResult result;
        fillColumns(_metadata, result);
        if (mysql_stmt_bind_result(statement, _bindings.data()) != 0) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_BIND_ERROR);
        }
        const MYSQL_FIELD* fields = mysql_fetch_fields(_metadata);
        int status = 0;
        //2.mysql_stmt_fetch 返回 0 表示一行，MYSQL_NO_DATA 表示读完，截断状态交给下面的补读流程处理。
        while ((status = mysql_stmt_fetch(statement)) != MYSQL_NO_DATA) {
            if (status != 0 && status != MYSQL_DATA_TRUNCATED) {
                ERR("MySQL预编译结果读取失败: code={}", mysql_stmt_errno(statement));
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_QUERY_ERROR);
            }
            ResultRow row;
            bool rebound = false;
            for (std::size_t index = 0; index < _bindings.size(); ++index) {
                if (_flags[index]) {
                    row.emplace_back(nullptr);
                    continue;
                }
                //3.字段超过缓冲区时按真实字节数扩容，fetch_column 从当前行该列的偏移 0 重新读取完整内容
                if (_lengths[index] > _buffers[index].size()) {
                    _buffers[index].resize(_lengths[index]);
                    _bindings[index].buffer = _buffers[index].data();
                    _bindings[index].buffer_length = static_cast<unsigned long>(_buffers[index].size());
                    if (mysql_stmt_fetch_column(statement, &_bindings[index], static_cast<unsigned int>(index), 0)) {
                        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_QUERY_ERROR);
                    }
                    rebound = true;
                } else if (_flags[_bindings.size() + index]) {
                    throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_QUERY_ERROR);
                }
                row.push_back(readCell(fields[index], _buffers[index].data(), _lengths[index]));
            }
            //4.整行转换完成后保存；扩容改变过地址时重新绑定，确保下一行写入新的缓冲区。
            result._rows.push_back(std::move(row));
            if (rebound && mysql_stmt_bind_result(statement, _bindings.data()) != 0) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_BIND_ERROR);
            }
        }
        return result;
    }

private:
    MYSQL_RES* _metadata;  // 借用外层 MySQLResult 的列信息，在整个读取期间有效，不由本类释放。
    std::vector<MYSQL_BIND> _bindings;  // 按结果列顺序排列的绑定信息，指向下面各列的接收存储。
    std::vector<std::vector<char>> _buffers;  // 每列一个可扩容的字节缓冲区，先按文本接收再转换类型。
    std::vector<unsigned long> _lengths;  // MySQL 填入的当前行各列实际字节数，可能大于初始缓冲区。
    std::unique_ptr<bool[]> _flags;  // 前半区 true 表示 SQL NULL，后半区 true 表示该列发生截断。
};

MySQLDatabase::MySQLDatabase(const MySQLConfig& config) : _config(config) {
    if (!_config.validConfig()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
}

MySQLDatabase::~MySQLDatabase() { disconnect(); }

void MySQLDatabase::connect() {
    //1.已连接则复用当前连接，否则准备线程环境并关闭此前失效但尚未释放的句柄
    if (_connected) {
        return;
    }
    prepareThread();
    disconnect();
    try {
        //2.创建连接句柄并设置网络超时和字符集，禁用本地文件导入，不启用多语句和自动重连
        _connection = mysql_init(nullptr);
        if (!_connection) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_CONNECTION_ERROR);
        }
        unsigned int localInfile = 0;
        // 自定义 TLS 模式和证书配置暂缓，沿用 MySQL 客户端默认的连接协商方式。
        // options 返回 0 表示设置成功；超时值按秒传入，任一选项失败都终止此次连接初始化。
        if (mysql_options(_connection, MYSQL_OPT_CONNECT_TIMEOUT, &_config._connectTimeoutSeconds)
            || mysql_options(_connection, MYSQL_OPT_READ_TIMEOUT, &_config._readTimeoutSeconds)
            || mysql_options(_connection, MYSQL_OPT_WRITE_TIMEOUT, &_config._writeTimeoutSeconds)
            || mysql_options(_connection, MYSQL_SET_CHARSET_NAME, _config._charset.c_str())
            || mysql_options(_connection, MYSQL_OPT_LOCAL_INFILE, &localInfile)) {
            fail(chat2Data::ErrorCode::DB_CONNECTION_ERROR, "options");
        }
        const auto compressed = _config._options.find("compress");
        if (compressed != _config._options.end() && compressed->second == "1"
            && mysql_options(_connection, MYSQL_OPT_COMPRESS, nullptr)) {
            fail(chat2Data::ErrorCode::DB_CONNECTION_ERROR, "compression");
        }
        const auto socket = _config._options.find("unixSocket");
        const char* socketPath = socket == _config._options.end() ? nullptr : socket->second.c_str();

        //3.建立物理连接并开启自动提交，连接标志传 0，不额外启用多语句等客户端能力
        // real_connect 返回空指针表示失败；设置字符集和自动提交则以返回 0 表示成功。
        if (!mysql_real_connect(_connection, _config._host.c_str(), _config._user.c_str(), _config._password.c_str(),
            _config._database.c_str(), _config._port, socketPath, 0)
            || mysql_set_character_set(_connection, _config._charset.c_str())
            || mysql_autocommit(_connection, true)) {
            fail(chat2Data::ErrorCode::DB_CONNECTION_ERROR, "connect");
        }
        //4.读取本连接的 sql_mode，按 NO_BACKSLASH_ESCAPES 和 ANSI_QUOTES 设置转义及双引号解释规则。
        const std::string modeQuery = "SELECT @@SESSION.sql_mode;";
        if (mysql_real_query(_connection, modeQuery.data(), static_cast<unsigned long>(modeQuery.size()))) {
            fail(chat2Data::ErrorCode::DB_CONNECTION_ERROR, "sql-mode");
        }
        MySQLResult modes(mysql_store_result(_connection));
        if (!modes._handle) {
            fail(chat2Data::ErrorCode::DB_CONNECTION_ERROR, "sql-mode-result");
        }
        const MYSQL_ROW row = mysql_fetch_row(modes._handle);
        if (!row || !row[0]) {
            fail(chat2Data::ErrorCode::DB_CONNECTION_ERROR, "sql-mode-value");
        }
        const std::string mode(row[0]);
        _dialect._backslashEscapes = mode.find("NO_BACKSLASH_ESCAPES") == std::string::npos;
        _dialect._ansiQuotes = mode.find("ANSI_QUOTES") != std::string::npos;
        //5.连接及读取规则全部准备成功后才标记可用，避免调用方使用初始化不完整的连接。
        _connected = true;
        INF("MySQL连接建立完成: database={}", _config._database);
    } catch (...) {
        // 任一步失败都先释放当前句柄并清除状态，再原样抛出错误。
        disconnect();
        throw;
    }
}

void MySQLDatabase::disconnect() noexcept {
    //1.存在连接时先准备清理所需的线程环境，即使线程初始化失败也继续尝试关闭句柄
    if (_connection) {
        try {
            prepareThread();
        } catch (...) {
            ERR("{}", "MySQL清理线程初始化失败，继续尝试关闭已有连接");
        }
        // 关闭物理连接会放弃未提交事务；不在单个驱动销毁时结束全局客户端环境。
        mysql_close(_connection);
        _connection = nullptr;
    }
    //2.关闭后同时清除连接与事务标记，重复调用不会再次释放同一连接。
    _connected = false;
    _inTransaction = false;
}

bool MySQLDatabase::isConnected() const noexcept { return _connected; }

bool MySQLDatabase::testConnection() {
    //1.未连接直接返回 false；已连接时确保当前线程具备客户端环境
    if (!_connected) {
        return false;
    }
    prepareThread();
    //2.实际发送心跳，失败时标记连接和事务不可继续使用，交给调用方显式重新连接。
    if (mysql_ping(_connection) != 0) {
        _connected = false;
        _inTransaction = false;
        WRN("MySQL心跳失败: code={}", mysql_errno(_connection));
        return false;
    }
    return true;
}

void MySQLDatabase::requireConnected() {
    if (!_connected) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_NOT_CONNECTED);
    }
    prepareThread();
}

void MySQLDatabase::fail(chat2Data::ErrorCode code, const char* stage, unsigned int nativeCode, const char* sqlState) {
    //1.预编译接口可以提供语句错误；未提供时读取连接错误，只记录阶段、错误码和错误状态
    if (!sqlState) {
        nativeCode = mysql_errno(_connection);
        sqlState = mysql_sqlstate(_connection);
    }
    ERR("MySQL操作失败: stage={}, code={}, state={}", stage, nativeCode, sqlState);
    //2.连接丢失或事务死锁后停止复用连接，不在语句对象仍存活时直接释放它依赖的连接。
    if (nativeCode == CR_SERVER_GONE_ERROR || nativeCode == CR_SERVER_LOST || nativeCode == ER_LOCK_DEADLOCK) {
        // 在途语句先完成异常清理，再由 disconnect/connect 关闭失效连接，避免语句句柄重复释放。
        _connected = false;
        _inTransaction = false;
    }
    //3.保留上层选择的项目错误类别，统一交给调用方处理。
    throw chat2Data::Chat2DataException(code);
}

QueryResult MySQLDatabase::executeQuery(const std::string& sql) { return execute(sql, nullptr, true); }
QueryResult MySQLDatabase::executeUpdate(const std::string& sql) { return execute(sql, nullptr, false); }

QueryResult MySQLDatabase::executePreparedQuery(const std::string& sql, const PreparedParams& params) {
    return execute(sql, &params, true);
}

QueryResult MySQLDatabase::executePreparedUpdate(const std::string& sql, const PreparedParams& params) {
    return execute(sql, &params, false);
}

QueryResult MySQLDatabase::execute(const std::string& sql, const PreparedParams* params, bool query) {
    //1.检查连接及查询/修改类别，事务中拒绝建表、删表等可能自动提交事务的结构操作
    requireConnected();
    const auto operation = SQLValidator::validate(sql, _dialect);
    if (SQLValidator::isReadOnly(operation._type) != query) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
    }
    if (_inTransaction && (operation._type == SQLType::CREATE || operation._type == SQLType::ALTER
        || operation._type == SQLType::DROP || operation._type == SQLType::TRUNCATE)) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_TRANSACTION_ERROR);
    }
    if (operation._sql.size() > std::numeric_limits<unsigned long>::max()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
    }
    QueryResult result;
    const bool reportsAffectedRows = operation._type == SQLType::INSERT || operation._type == SQLType::UPDATE
        || operation._type == SQLType::DELETE || operation._type == SQLType::REPLACE;
    if (params) {
        //2.有参数列表则先预编译并核对参数数量，绑定数据保持存活到执行完成，异常时局部对象自动清理
        MySQLStatement statement(_connection);
        if (mysql_stmt_prepare(statement._handle, operation._sql.data(),
                               static_cast<unsigned long>(operation._sql.size()))) {
            fail(chat2Data::ErrorCode::DB_PREPARE_ERROR, "prepare", mysql_stmt_errno(statement._handle),
                 mysql_stmt_sqlstate(statement._handle));
        }
        // param_count 是编译后的占位符数量；bind_param 和 execute 返回 0 才表示对应操作成功。
        if (mysql_stmt_param_count(statement._handle) != params->size()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_BIND_ERROR);
        }
        ParamBinder binder(*params);
        if (!params->empty() && mysql_stmt_bind_param(statement._handle, binder.get())) {
            fail(chat2Data::ErrorCode::DB_BIND_ERROR, "bind-parameters", mysql_stmt_errno(statement._handle),
                 mysql_stmt_sqlstate(statement._handle));
        }
        if (mysql_stmt_execute(statement._handle)) {
            fail(chat2Data::ErrorCode::DB_QUERY_ERROR, "prepared-execute", mysql_stmt_errno(statement._handle),
                 mysql_stmt_sqlstate(statement._handle));
        }
        // 有列信息就完整读取，包括修改语句可能产生的数据；没有列的修改语句只读取影响行数。
        MySQLResult metadata(mysql_stmt_result_metadata(statement._handle));
        if (metadata._handle) {
            ResultBinder reader(metadata._handle);
            try {
                result = reader.read(statement._handle);
            } catch (const chat2Data::Chat2DataException& error) {
                fail(error.getErrorCode(), "prepared-result", mysql_stmt_errno(statement._handle),
                     mysql_stmt_sqlstate(statement._handle));
            }
        } else if (query || mysql_stmt_field_count(statement._handle) != 0) {
            fail(chat2Data::ErrorCode::DB_QUERY_ERROR, "prepared-metadata");
        }
        if (!query) {
            const auto affected = mysql_stmt_affected_rows(statement._handle);
            if (affected == static_cast<my_ulonglong>(-1)) {
                fail(chat2Data::ErrorCode::DB_QUERY_ERROR, "prepared-affected-rows");
            }
            result._affectedRows = reportsAffectedRows ? affected : 0;
        }
    } else {
        //3.无参数列表则直接执行，store_result 接管完整原生结果，按实际字节数逐行复制到项目结果
        // real_query 按给定字节长度发送同一份已校验文本，返回 0 表示执行成功。
        if (mysql_real_query(_connection, operation._sql.data(), static_cast<unsigned long>(operation._sql.size()))) {
            fail(chat2Data::ErrorCode::DB_QUERY_ERROR, "execute");
        }
        MySQLResult rows(mysql_store_result(_connection));
        if (rows._handle) {
            fillColumns(rows._handle, result);
            const MYSQL_FIELD* fields = mysql_fetch_fields(rows._handle);
            MYSQL_ROW values = nullptr;
            while ((values = mysql_fetch_row(rows._handle))) {
                // fetch_row 返回的地址仅用于当前原生结果；lengths 区分空串和含空字符的完整数据。
                const unsigned long* lengths = mysql_fetch_lengths(rows._handle);
                if (!lengths) {
                    fail(chat2Data::ErrorCode::DB_QUERY_ERROR, "row-lengths");
                }
                ResultRow row;
                for (std::size_t index = 0; index < result.getColumnCount(); ++index) {
                    row.push_back(readCell(fields[index], values[index], lengths[index]));
                }
                result._rows.push_back(std::move(row));
            }
            if (mysql_errno(_connection)) {
                fail(chat2Data::ErrorCode::DB_QUERY_ERROR, "fetch");
            }
        } else if (query || mysql_field_count(_connection) != 0) {
            fail(chat2Data::ErrorCode::DB_QUERY_ERROR, "store-result");
        }
        if (!query) {
            const auto affected = mysql_affected_rows(_connection);
            if (affected == static_cast<my_ulonglong>(-1)) {
                fail(chat2Data::ErrorCode::DB_QUERY_ERROR, "affected-rows");
            }
            result._affectedRows = reportsAffectedRows ? affected : 0;
        }
    }
    //4.全部执行和读取完成才设置成功状态，按值返回独立结果，局部原生资源随作用域结束自动释放。
    result._success = true;
    DBG("MySQL语句执行完成: query={}, rows={}, affectedRows={}", query, result.getRowCount(), result._affectedRows);
    return result;
}

void MySQLDatabase::beginTransaction() {
    //1.确认连接可用且没有已开启的事务，避免把新的业务操作混入旧事务
    requireConnected();
    if (_inTransaction) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_TRANSACTION_ERROR);
    }
    //2.关闭自动提交，后续修改在同一连接等待 commit 或 rollback，成功后才设置事务标记。
    if (mysql_autocommit(_connection, false)) {
        fail(chat2Data::ErrorCode::DB_TRANSACTION_ERROR, "begin");
    }
    _inTransaction = true;
    DBG("{}", "MySQL事务已开启");
}

void MySQLDatabase::commit() {
    //1.确认当前连接确有驱动开启的事务，没有事务时拒绝提交
    requireConnected();
    if (!_inTransaction) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_TRANSACTION_ERROR);
    }
    //2.提交失败时结果可能不明确，标记连接失效并上报，不能自动重试同一批写入。
    if (mysql_commit(_connection)) {
        // 服务端可能已提交但响应丢失，连接不再复用，也不自动重放写操作。
        _connected = false;
        _inTransaction = false;
        fail(chat2Data::ErrorCode::DB_TRANSACTION_ERROR, "commit");
    }
    //3.提交成功后结束本地事务状态并恢复自动提交，恢复失败也停止复用连接。
    _inTransaction = false;
    if (mysql_autocommit(_connection, true)) {
        _connected = false;
        fail(chat2Data::ErrorCode::DB_TRANSACTION_ERROR, "restore-autocommit-after-commit");
    }
    INF("{}", "MySQL事务提交完成");
}

void MySQLDatabase::rollback() {
    //1.确认连接可用，没有已开启事务时直接返回，支持异常路径重复清理
    requireConnected();
    if (!_inTransaction) {
        return;
    }
    //2.回滚未提交修改，失败时标记连接失效，避免继续使用状态无法确认的事务。
    if (mysql_rollback(_connection)) {
        _connected = false;
        _inTransaction = false;
        fail(chat2Data::ErrorCode::DB_TRANSACTION_ERROR, "rollback");
    }
    //3.回滚成功后清除事务状态并恢复自动提交，恢复失败同样上报并停止复用连接。
    _inTransaction = false;
    if (mysql_autocommit(_connection, true)) {
        _connected = false;
        fail(chat2Data::ErrorCode::DB_TRANSACTION_ERROR, "restore-autocommit-after-rollback");
    }
    INF("{}", "MySQL事务已回滚");
}

std::string MySQLDatabase::quoteIdentifier(const std::string& name) const {
    if (!SQLValidator::isValidColumnName(name)) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    return '`' + name + '`';
}

}  // namespace databaseService
