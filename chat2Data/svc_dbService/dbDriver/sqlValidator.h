#pragma once

#include <string>
#include <map>
#include <vector>

#include "databaseSchema.h"

namespace databaseService {
// 保存当前连接解释引号和转义符的规则，避免校验器和数据库对同一段 SQL 的理解不同。
struct SQLDialect {
    DBType _type = DBType::MYSQL;  // 数据库种类 MYSQL 或 SQLITE，决定哪些注释和名称引号有效。
    bool _backslashEscapes = true;  // MySQL 字符串中 true 表示反斜杠用于转义，false 表示普通字符。
    bool _ansiQuotes = false;  // MySQL 中 true 把双引号内容当作表名或列名，false 当作字符串。
};

// 记录通过项目校验的 SQL 文本、操作类型和引用的表，供业务层决定直接查询还是先创建副表。
struct SQLStatement {
    std::string _sql;  // 去掉注释和首尾空白的单条 SQL，保留末尾分号和字符串内部原文，供实际执行。
    SQLType _type = SQLType::UNKNOWN;  // SELECT、UPDATE 等操作类型；WITH 按临时查询定义之后的主体分类。
    std::vector<std::string> _tables;  // 需要考虑的表名已去重，WITH 定义的临时查询名不在其中。
    std::string _objectType;  // 结构操作的 TABLE、INDEX 或 VIEW，普通数据操作为空。
    std::string _renameTarget;  // 表重命名后的目标名称，业务层复制原表时要排除它。
    std::string _objectName;  // 结构操作的第一个对象名，DROP INDEX 可据此查所属表。
};

/**
 * @brief 把 SQL 拆成单词、名称、字符串和符号，再按各自的位置判断操作类型、语句边界和引用的表。
 * @note 只检查项目支持的结构和固定危险模式，完整 SQL 语法由数据库检查，表归属与权限由业务层检查。
 */
class SQLValidator {
public:
    /**
     * @brief 按表引用的位置替换名称。例如改写表名 A 时，列 A 和字符串 'A' 保持原样。
     * @param replacements 原表到已引用副表名称的映射；值由驱动 quoteIdentifier 生成。
     * @param indexReplacement 结构操作对象为 INDEX 时使用的已引用索引名称，空字符串保持索引名。
     * @throws chat2Data::Chat2DataException 不符合当前扫描和表引用规则时抛 DB_INVALID_SQL。
     */
    static std::string rewriteSQL(const std::string& sql,
        const std::map<std::string, std::string>& replacements, const SQLDialect& dialect,
        const std::string& indexReplacement = "");
    /**
     * @brief 检查单条 SQL 的执行规则，返回供驱动实际执行的文本和分析结果。
     * @param sql 待执行 SQL，要求非空且以分号结束，仅允许一条语句。
     * @param dialect 与目标数据库连接一致的注释、引号和转义规则，默认按 MySQL 规则读取。
     * @return 去注释及首尾空白的 SQL、主体操作类型和去重的实际表引用。
     * @throws chat2Data::Chat2DataException 结构无效或不支持抛 DB_INVALID_SQL，命中危险模式抛 DB_DANGEROUS_SQL。
     */
    static SQLStatement validate(const std::string& sql, const SQLDialect& dialect = SQLDialect());
    /**
     * @brief 识别外层操作。WITH 内部即使包含 SELECT，外层仍可能执行修改。这里只分类，不做完整校验。
     * @param sql 待分析文本，此方法不要求末尾分号，也不执行完整的危险模式和单语句检查。
     * @param dialect 读取注释、引号和转义的规则。
     * @return 支持的 SQLType；扫描失败、WITH 结构无效或操作不支持时返回 UNKNOWN。
     */
    static SQLType getSQLType(const std::string& sql, const SQLDialect& dialect = SQLDialect());
    /**
     * @brief 先识别 SQL 文本的操作类型，再判断是否属于查询类。
     * @param sql 待分析的 SQL 文本。
     * @param dialect 读取注释、引号和转义的规则。
     * @return SELECT、SHOW 或 DESC 返回 true，其他类型或识别失败返回 false，不代表 SQL 已通过执行校验。
     */
    static bool isReadOnlySQL(const std::string& sql, const SQLDialect& dialect = SQLDialect());
    /**
     * @brief 识别已知的修改类型。返回 false 时也可能是无法识别，不能据此推断语句可作为查询执行。
     * @param sql 待分析的 SQL 文本。
     * @param dialect 读取注释、引号和转义的规则。
     * @return 能识别且不是查询类返回 true；查询类或 UNKNOWN 返回 false，不代表允许执行。
     */
    static bool isModifyingSQL(const std::string& sql, const SQLDialect& dialect = SQLDialect());
    /**
     * @brief 已有 validate() 的分析结果时直接按类型判断，避免为区分查询和修改再次扫描整条 SQL。
     * @param type 已识别的 SQL 操作类型。
     * @return SELECT、SHOW 或 DESC 返回 true，其他类型返回 false，不读取或修改 SQL 文本。
     */
    static bool isReadOnly(SQLType type) noexcept;
    /**
     * @brief 检查未加引号的单个表名，供表引用提取和业务层组织 SQL 使用。
     * @param name UTF-8 名称，1 至 64 个字符；允许字母、数字、下划线、常用汉字及非连续的点和连接符。
     * @return 符合上述规则返回 true，允许数字开头；UTF-8 或名称格式无效返回 false。
     * @note 64 字符采用 MySQL 名称上限，SQLite 也使用项目统一限制；db.table 由提取函数逐段检查。
     */
    static bool isValidTableName(const std::string& name);
    /**
     * @brief 检查未加引号的单个列名，也供驱动引用表名或列名时使用。
     * @param name 字符范围和长度与表名规则相同，允许数字开头。
     * @return 名称合法返回 true，UTF-8、长度、字符或开头不符合规则返回 false。
     */
    static bool isValidColumnName(const std::string& name);
    /**
     * @brief 检查 MySQL 连接配置中的数据库名。
     * @param name 1 至 64 个 ASCII 字符，允许字母、数字、下划线及非连续的点和连接符，允许数字开头。
     * @return 合法返回 true；包含中文、空字符或其他不允许的字符等情况返回 false。
     */
    static bool isValidDatabaseName(const std::string& name);
    /**
     * @brief 找出需要访问的表。保留 JOIN 和子查询引用的实际表，排除 WITH 为查询结果起的临时名称。
     * @param sql 待分析的 SQL 文本，只执行扫描、类型识别和表引用提取，不代替 validate 的执行检查。
     * @param dialect 读取规则，也决定是否识别 SQLite 查询列、索引等结构信息的函数。
     * @return 去重且保留大小写的表引用列表；没有实际表引用时可为空。
     * @throws chat2Data::Chat2DataException 无法扫描、识别主体或提取支持的表引用结构时抛 DB_INVALID_SQL。
     * @note 结构信息函数的参数及只指明索引名的操作，仍需业务层查询所属表并检查归属和权限。
     */
    static std::vector<std::string> extractTableNames(const std::string& sql,
                                                     const SQLDialect& dialect = SQLDialect());
    /** @brief 去掉文本两端的 ASCII 空白。 @param sql 原始文本。 @return 中间内容不变的文本副本。 */
    static std::string trim(const std::string& sql);
    /**
     * @brief 将引号外的 SQL 注释替换为空格，避免相邻单词粘连，保留引号内部原文。
     * @param sql 原始 SQL 文本，不要求单条语句或末尾分号。
     * @param dialect 用于区分注释、字符串和被引号包住的名称的数据库规则。
     * @return 去注释后的 SQL，保留原有首尾空白。
     * @throws chat2Data::Chat2DataException 扫描发现空字符、未闭合引号或注释、括号不匹配等抛 DB_INVALID_SQL。
     */
    static std::string removeComments(const std::string& sql, const SQLDialect& dialect = SQLDialect());
    /**
     * @brief 先去掉注释，再去掉首尾空白，供显示或后续处理使用。
     * @param sql 原始 SQL 文本，不自动补分号，不改变字符串内容和单词大小写。
     * @param dialect 读取注释、引号和转义的规则。
     * @return 处理后的 SQL 文本，不表示已通过执行检查。
     * @throws chat2Data::Chat2DataException 扫描失败时沿用 removeComments 的 DB_INVALID_SQL 异常。
     */
    static std::string normalizeSQL(const std::string& sql, const SQLDialect& dialect = SQLDialect());
    /**
     * @brief 用布尔值判断 SQL 是否通过 validate 的项目执行规则。
     * @param sql 待执行的 SQL 文本。
     * @param dialect 与目标数据库连接一致的读取规则。
     * @return validate 正常完成返回 true，捕获其项目异常时返回 false，不实际连接数据库检查完整语法。
     */
    static bool isValidSQL(const std::string& sql, const SQLDialect& dialect = SQLDialect());
};

}  // namespace databaseService
