#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace databaseService {

// 可创建的数据库驱动种类，用于工厂选择配置和 SQL 校验规则。
enum class DBType { MYSQL, SQLITE };
// SQL 按真正执行的操作分类。例如 WITH 中先查询再在外层 UPDATE，整条语句按 UPDATE 处理。
enum class SQLType { SELECT,
    SHOW,
    DESC,
    INSERT,
    UPDATE,
    DELETE,
    REPLACE,
    TRUNCATE,
    CREATE,
    DROP, ALTER, UNKNOWN };
// 参数和查询结果共用一套类型标记。例如空单元格用 NULL_VALUE，输入空文本则用 STRING。
enum class ParamType { NULL_VALUE, INT, DOUBLE, STRING, BOOL };

// 工厂通过这个基类接收不同配置，先核对配置与驱动是否匹配，再由具体驱动检查字段。
struct DBConfig {
    /** @brief 允许通过配置基类指针释放具体配置对象。 */
    virtual ~DBConfig() = default;
    /** @brief 检查配置字段是否符合规则，不建立连接。 @return 配置合法为 true，否则为 false。 */
    virtual bool validConfig() const = 0;
};

// 保存 MySQL 地址、认证、超时和当前支持的扩展选项，构造驱动时复制保存，连接时交给 MySQL 客户端库。
struct MySQLConfig : DBConfig {
    std::string _host = "172.18.0.2";  // MySQL 地址。
    unsigned int _port = 3306;  // TCP 端口。
    std::string _user;  // 登录用户名。
    std::string _password;  // 登录密码，不写日志。
    std::string _database;  // 默认数据库名。
    std::string _charset = "utf8mb4";  // 客户端字符集。
    std::size_t _minPoolSize = 1;  // 为上层连接池预留的最小连接数，本驱动不会据此创建额外连接。
    std::size_t _maxPoolSize = 10;  // 为上层连接池预留的连接数上限，必须非零且不小于最小值。
    unsigned int _connectTimeoutSeconds = 5;  // 连接超时，单位秒。
    unsigned int _readTimeoutSeconds = 30;  // 网络读取超时，单位秒，不等同于 SQL 执行时限。
    unsigned int _writeTimeoutSeconds = 30;  // 网络写入超时，单位秒。
    // TODO: 自定义 TLS 模式、CA 证书及客户端证书/私钥配置列为后续扩展，当前使用客户端默认连接策略。
    std::unordered_map<std::string, std::string> _options;  // unixSocket 为本地套接字路径；compress 的 0/1 表示关/开压缩。

    /**
     * @brief 检查必填字段、端口与超时、连接池预留值及当前支持的扩展选项。
     * @return 字段合法返回 true；空地址/用户名/数据库名、非法范围、空字符或未知选项等返回 false。
     * @note 端口范围为 1 至 65535，超时单位为秒且不能为 0。
     *       不检查账号是否能登录或服务器是否可达，这些由连接过程确认。
     */
    bool validConfig() const override;
};

// 文件路径指向本地数据库。使用 :memory: 时，两个连接即使配置相同，也各自拥有独立的数据。
struct SQLiteConfig : DBConfig {
    std::string _filePath;  // 数据库文件路径；:memory: 创建当前连接独占的内存数据库。
    bool _readonly = false;  // true 以只读方式打开现有文件，false 保留读写和允许创建的行为。

    /** @brief 检查路径文本。 @return 非空且不含空字符返回 true；文件能否打开由连接过程确认。 */
    bool validConfig() const override;
};

// 描述一列的名称、数据库类型和约束，供需要组织表结构信息的业务代码使用。
struct ColumnInfo {
    std::string _name;  // 列名。
    std::string _type;  // 数据库列类型。
    bool _nullable = true;  // true 允许 SQL NULL，false 表示该列不允许 NULL。
    bool _primaryKey = false;  // true 表示该列属于主键，false 表示不属于主键。
    bool _autoIncrement = false;  // true 表示该列具有自增属性，false 表示没有该属性。
    std::optional<std::string> _defaultValue;  // 默认值的 SQL 表达文本；nullopt 表示未设置，文本 NULL 表示默认 NULL。
    std::size_t _maxLength = 0;  // 字符串最大长度，0 表示未指定。
};

// 描述一个索引，列名列表保留定义顺序，供表结构信息展示或后续组织 SQL 使用。
struct IndexInfo {
    std::string _name;  // 索引名。
    std::vector<std::string> _columns;  // 按索引顺序保存列名。
    bool _unique = false;  // true 表示唯一索引，false 表示普通索引。
};

// 汇总一张表的列、主键和索引定义；此结构只保存信息，不负责查询数据库或创建表。
struct TableInfo {
    std::string _name;  // 表名。
    std::vector<ColumnInfo> _columns;  // 按表定义顺序保存列信息。
    std::vector<std::string> _primaryKeys;  // 按主键顺序保存列名。
    std::vector<IndexInfo> _indexes;  // 表的索引定义。
    std::string _comment;  // 表注释。
};

/**
 * @brief 用同一种对象保存传给数据库的参数和读回的单元格，类型标记决定绑定和输出方式。
 * @note 各构造函数复制保存传入值；整数统一使用有符号 64 位范围，字符串保留字节长度和内部空字符。
 *       转换方法用于读取或转换当前值，转换失败使用各方法约定的默认值，不改变原始类型。
 */
class PreparedParam {
public:
    /** @brief 构造一个 SQL NULL 单元格，可用 isNull 判断。 */
    PreparedParam();
    /** @brief 显式用 nullptr 构造 SQL NULL 单元格。 */
    PreparedParam(std::nullptr_t);
    /** @brief 保存 int 整数，内部转换为有符号 64 位整数。 @param value 原始整数。 */
    PreparedParam(int value);
    /** @brief 保存 unsigned int 整数，内部转换为有符号 64 位整数。 @param value 原始整数。 */
    PreparedParam(unsigned int value);
    /** @brief 保存 long 整数，内部转换为有符号 64 位整数。 @param value 原始整数。 */
    PreparedParam(long value);
    /** @brief 保存 unsigned long 整数，超出有符号 64 位范围时抛 DB_INVALID_ARGUMENT。 @param value 原始整数。 */
    PreparedParam(unsigned long value);
    /** @brief 保存有符号 64 位整数。 @param value 原始整数。 */
    PreparedParam(long long value);
    /** @brief 保存无符号整数，超出有符号 64 位范围时抛 DB_INVALID_ARGUMENT。 @param value 原始整数。 */
    PreparedParam(unsigned long long value);
    /** @brief 保存浮点数，NaN 或正负无穷值抛 DB_INVALID_ARGUMENT。 @param value 待保存的有限浮点数。 */
    PreparedParam(double value);
    /** @brief 保存布尔值并保留 BOOL 类型。 @param value true 或 false。 */
    PreparedParam(bool value);
    /** @brief 复制完整字符串，保留内部空字符和空串。 @param value 原始字符串。 */
    PreparedParam(const std::string& value);
    /** @brief 复制 C 字符串直到空字符，空指针构造 SQL NULL。 @param value 有效 C 字符串地址或 nullptr。 */
    PreparedParam(const char* value);

    /** @brief 获取当前保存的类型，供参数绑定和结果序列化选择对应分支。 @return 构造时确定的 ParamType。 */
    ParamType getType() const noexcept;
    /** @brief 判断是否为 SQL NULL。 @return NULL_VALUE 返回 true，空串、0 和 false 等有效值返回 false。 */
    bool isNull() const noexcept;
    /**
     * @brief 将单元格读取为有符号 64 位整数。
     * @return 整数直接返回，布尔值转为 0/1，范围内浮点数截去小数，字符串须完整解析；无效或越界返回 0。
     */
    std::int64_t asInt() const;
    /** @brief 将数值、布尔值或可完整解析的字符串转为浮点数。 @return 转换值，无效或非有限值返回 0.0。 */
    double asDouble() const;
    /** @brief 将值读取为文本。 @return 字符串原文、数字文本或 true/false；SQL NULL 返回空串。 */
    std::string asString() const;
    /**
     * @brief 将值读取为布尔值，字符串先去首尾空白并忽略 ASCII 大小写。
     * @return 数值非零、布尔 true、字符串 true 或 1 返回 true；其他字符串、NULL 和零值返回 false。
     */
    bool asBool() const;

private:
    ParamType _type = ParamType::NULL_VALUE;  // 指定下列哪个字段有效，NULL_VALUE 表示没有非空数据值。
    std::int64_t _intValue = 0;  // INT 类型的有符号 64 位值。
    double _doubleValue = 0.0;  // DOUBLE 类型的有限浮点值。
    std::string _stringValue;  // STRING 类型的原始字节，保留长度和内部空字符。
    bool _boolValue = false;  // BOOL 类型的值，true 为真，false 为假。
};

// 按占位符顺序保存参数。例如 WHERE id = ? AND name = ? 要依次放入编号和姓名。
using PreparedParams = std::vector<PreparedParam>;
// 一行的值按列顺序排列，_columnNames 中下标为 i 的列对应这一行下标为 i 的单元格。
using ResultRow = std::vector<PreparedParam>;

/**
 * @brief 保存一次执行得到的列、行和状态。即使查询没有匹配的行，页面仍可用列信息显示表头。
 * @note 容器自行管理内存，驱动按值返回此对象；不保存数据库游标或原生结果句柄，不依赖连接继续存活。
 */
struct QueryResult {
    std::vector<std::string> _columnNames;  // 结果列名，零行查询也保留。
    std::vector<std::string> _columnTypes;  // 对应列的数据库类型，表达式可为 UNKNOWN。
    std::vector<ResultRow> _rows;  // 每行单元格与列名一一对应，NULL 与空串独立保存。
    std::uint64_t _affectedRows = 0;  // 数据修改影响的行数。查询和建表等结构操作为 0。
    bool _success = false;  // true 表示驱动完整执行成功，false 为默认或上层组织的失败状态。
    std::string _error;  // 供上层组织失败结果；驱动操作失败直接抛异常。

    /** @brief 获取结果的列数。 @return 列名列表的长度，零行查询也可大于 0。 */
    std::size_t getColumnCount() const noexcept;
    /** @brief 获取已完整读取的数据行数。 @return 行列表的长度，零行查询为 0。 */
    std::size_t getRowCount() const noexcept;
    /**
     * @brief 读取指定行，不复制整行数据。
     * @param index 从 0 开始的行下标，必须小于 getRowCount()。
     * @return 当前结果内部行的只读引用，使用期间结果对象及该行必须保持有效。
     * @throws chat2Data::Chat2DataException 下标越界时抛 DB_INVALID_ARGUMENT。
     */
    const ResultRow& getRow(std::size_t index) const;
    /** @brief 读取执行状态。 @return _success 为 true 表示完整成功，false 表示未标记成功。 */
    bool isSuccess() const noexcept;
    /** @brief 读取上层保存的错误描述。 @return 对内部错误文本的只读引用，驱动后端故障直接抛异常。 */
    const std::string& getError() const noexcept;
    /**
     * @brief 把列信息、数据行、影响行数和执行状态转换为 JSON 文本，供上层组织响应。
     * @return 含 success、error、affectedRows、columns 和 rows 字段的 JSON，单元格保留对应的数据类型。
     * @throws chat2Data::Chat2DataException 列信息不配对、行列数量不一致或序列化失败时抛 DB_JSON_ERROR。
     */
    std::string toJson() const;
};

}  // namespace databaseService
