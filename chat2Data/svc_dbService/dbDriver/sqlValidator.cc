#include <algorithm>
#include <codecvt>
#include <locale>
#include <map>
#include <set>
#include <utility>

#include "errorHandler.h"
#include "sqlValidator.h"

namespace databaseService {
namespace {

// 标记 SQL 片段的类别，供后续区分真正的操作关键字、普通字符串和被引用的名称。
enum class TokenType {
    WORD,  // 没有被引号包住的单词，可能是关键字，也可能是表名或列名。
    IDENTIFIER,  // 被反引号、双引号或 SQLite 方括号包住的表名、列名等名称。
    STRING,  // 单引号等包住的字符串，其中的分号和注释标记都属于普通内容。
    NUMBER,  // 数字片段，扫描时只保存文本，不在此处转换数值或检查完整数字语法。
    SYMBOL  // 单个运算符、括号或分号等符号，多字符运算符由后续按相邻片段识别。
};

// 保存一个 SQL 片段供关键字比较和名称提取使用，执行 SQL 时仍使用保留原始写法的文本。
struct Token {
    TokenType _type;  // 片段类别，比较关键字前先检查类别，避免把字符串或引用名称当作操作。
    std::string _value;  // 分析用内容：普通单词转为 ASCII 大写，引用内容去外层引号并处理扫描器支持的转义。
    std::string _source;  // 这个片段在原始 SQL 中的写法，保留大小写、引号等。
};
// 保存一次扫描的中间材料，类型识别、危险模式检查和表名提取共用同一份片段列表。
struct ScanResult {
    std::string _sql;  // 注释替换为空格后的 SQL，保留首尾空白和引号内原文，最后由 validate 去首尾空白。
    std::vector<Token> _tokens;  // 按出现顺序保存单词、名称、字符串、数字和符号，不保存空白及注释。
};

/**
 * @brief 判断字符是否为项目认可的 ASCII 空白，供 SQL 扫描和去除首尾空白使用。
 * @param value 待检查的单个字符。
 * @return 空格、制表符、回车、换行、换页或垂直制表符返回 true，其他字符返回 false。
 */
bool isSpace(char value) {
    return value == ' ' || value == '\t' || value == '\r' || value == '\n' || value == '\f' || value == '\v';
}

/**
 * @brief 将文本中的 ASCII 小写字母转为大写，供关键字和 WITH 临时查询名比较使用。
 * @param value 待转换的文本副本，不修改调用方的原字符串。
 * @return 转换后的文本；中文等非 ASCII 字符和其他字符保持原样。
 */
std::string upperASCII(std::string value) {
    for (auto& character : value) {
        if (character >= 'a' && character <= 'z') {
            character = static_cast<char>(character - 'a' + 'A');
        }
    }
    return value;
}

/**
 * @brief 判断片段是否为指定的普通单词，避免把字符串或引号包住的名称当作关键字。
 * @param token scanSQL 拆分得到的片段，其中 WORD 的内容已转为 ASCII 大写。
 * @param word 要匹配的大写单词，例如 SELECT 或 FROM。
 * @return 类型为 WORD 且内容与 word 相同返回 true，否则返回 false。
 */
bool isWord(const Token& token, const std::string& word) {
    return token._type == TokenType::WORD && token._value == word;
}

/**
 * @brief 判断片段是否为指定符号，供括号匹配、语句边界和操作符检查使用。
 * @param token scanSQL 拆分得到的片段。
 * @param symbol 要匹配的单字符符号，例如分号、左括号或等号。
 * @return 类型为 SYMBOL 且内容与 symbol 相同返回 true，否则返回 false。
 */
bool isSymbol(const Token& token, const std::string& symbol) {
    return token._type == TokenType::SYMBOL && token._value == symbol;
}

/**
 * @brief 判断片段能否作为名称候选，供读取表名和 WITH 临时查询名使用。
 * @param token 待检查的片段。
 * @return WORD 或 IDENTIFIER 返回 true，字符串、数字和符号返回 false。
 * @note 此处只判断片段类别，具体名称格式由对应的名称校验接口检查。
 */
bool isName(const Token& token) {
    return token._type == TokenType::WORD || token._type == TokenType::IDENTIFIER;
}

/**
 * @brief 去掉 SQL 注释并拆成单词、名称、字符串、数字和符号，供后续检查共用一次扫描结果。
 * @param sql 待扫描的原始 SQL，是否为单条语句和是否有末尾分号由后续方法检查。
 * @param dialect 当前数据库种类及引号、反斜杠规则，应与实际数据库连接一致。
 * @return 去注释但未去首尾空白的 SQL，以及不含空白和注释的片段列表；引号内的原文保持不变。
 * @throws chat2Data::Chat2DataException 空字符、未闭合引号或注释、括号不匹配、可执行注释抛 DB_INVALID_SQL。
 */
ScanResult scanSQL(const std::string& sql, const SQLDialect& dialect) {
    ScanResult result;
    // 只统计字符串和注释外尚未闭合的左括号，供后续按括号跳过整段内容使用。
    int depth = 0;
    for (std::size_t index = 0; index < sql.size();) {
        const char character = sql[index];
        if (character == '\0') {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
        }
        if (isSpace(character)) {
            result._sql.push_back(character);
            ++index;
            continue;
        }

        //1.按数据库规则识别行注释和块注释，用空格替换整段，防止前后单词粘连
        const bool dashComment = character == '-' && index + 1 < sql.size() && sql[index + 1] == '-'
            && (dialect._type == DBType::SQLITE || index + 2 == sql.size() || isSpace(sql[index + 2]));
        // MySQL 要求 -- 后为空白或已到文本末尾；SQLite 直接识别 --，确认后跳到换行或文本末尾。
        if (dashComment || (character == '#' && dialect._type == DBType::MYSQL)) {
            while (index < sql.size() && sql[index] != '\n') {
                if (sql[index++] == '\0') {
                    throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
                }
            }
            result._sql.push_back(' ');
            continue;
        }
        // 块注释从 /* 读取到后面的 */，未找到结尾则拒绝，不能只删除开头标记后继续执行。
        if (character == '/' && index + 1 < sql.size() && sql[index + 1] == '*') {
            // /*! ... */ 在 MySQL 中可能携带可执行 SQL，当前直接拒绝，不能按普通注释删除。
            if (index + 2 < sql.size() && sql[index + 2] == '!') {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
            }
            const auto end = sql.find("*/", index + 2);
            if (end == std::string::npos || sql.find('\0', index) < end) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
            }
            index = end + 2;
            result._sql.push_back(' ');
            continue;
        }

        //2.遇到引号就读取完整的字符串或名称，内部的分号和注释标记都作为内容保留
        if (character == '\'' || character == '"' || character == '`'
            || (character == '[' && dialect._type == DBType::SQLITE)) {
            // 保存开头位置再跨过引号；方括号以 ] 结束，其他引用以同种引号结束。
            const std::size_t begin = index++;
            const char endQuote = character == '[' ? ']' : character;
            // 反引号和方括号包住名称，双引号按数据库及 ANSI_QUOTES 设置解释，单引号包住字符串。
            const bool identifier = character == '`' || character == '['
                || (character == '"' && (dialect._type == DBType::SQLITE || dialect._ansiQuotes));
            std::string value;
            bool closed = false;
            while (index < sql.size()) {
                char current = sql[index++];
                if (current == '\0') {
                    break;
                }
                if (current == endQuote) {
                    // 连续两个相同引号表示内容中的一个引号，例如 'Tom''s'，此时继续读取。
                    if (character != '[' && index < sql.size() && sql[index] == endQuote) {
                        value.push_back(current);
                        ++index;
                        continue;
                    }
                    closed = true;
                    break;
                }
                // MySQL 字符串启用反斜杠转义时，连同后一个字符一起读取，避免把转义引号当作结尾。
                if (current == '\\' && !identifier && dialect._type == DBType::MYSQL
                    && dialect._backslashEscapes && index < sql.size()) {
                    current = sql[index++];
                    if (current == '\0') {
                        break;
                    }
                }
                value.push_back(current);
            }
            if (!closed) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
            }
            // 原文保留外层引号和转义写法用于执行，value 只供分析，整个引用内容生成一个片段。
            const std::string source = sql.substr(begin, index - begin);
            result._sql += source;
            result._tokens.push_back({identifier ? TokenType::IDENTIFIER : TokenType::STRING, value, source});
            continue;
        }

        //3.拆分引号外的普通单词、数字和单字符符号，同时检查右括号是否有对应的左括号
        const unsigned char byte = static_cast<unsigned char>(character);
        if ((character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z')
            || character == '_' || byte >= 0x80) {
            const std::size_t begin = index++;
            // 单词后续字符可含字母、数字、下划线、$ 和非 ASCII 字节，具体名称格式由后续接口校验。
            while (index < sql.size()) {
                const unsigned char next = static_cast<unsigned char>(sql[index]);
                if (!((next >= 'a' && next <= 'z') || (next >= 'A' && next <= 'Z')
                      || (next >= '0' && next <= '9') || next == '_' || next == '$' || next >= 0x80)) {
                    break;
                }
                ++index;
            }
            const std::string value = sql.substr(begin, index - begin);
            result._sql += value;
            result._tokens.push_back({TokenType::WORD, upperASCII(value), value});
        } else if (character >= '0' && character <= '9') {
            const std::size_t begin = index++;
            while (index < sql.size() && ((sql[index] >= '0' && sql[index] <= '9') || sql[index] == '.')) {
                ++index;
            }
            const std::string value = sql.substr(begin, index - begin);
            result._sql += value;
            result._tokens.push_back({TokenType::NUMBER, value, value});
        } else {
            if (character == '(') {
                ++depth;
            } else if (character == ')' && --depth < 0) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
            }
            result._sql.push_back(character);
            result._tokens.push_back({TokenType::SYMBOL, std::string(1, character), std::string(1, character)});
            ++index;
        }
    }
    //4.扫描结束时仍有左括号未闭合，说明 SQL 结构不完整，拒绝返回扫描结果
    if (depth != 0) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
    }
    return result;
}

/**
 * @brief 跳过一整段括号内容，供 findRoot 越过 WITH 的列名列表或临时查询主体。
 * @param tokens scanSQL 拆分得到的片段列表，字符串中的括号不会成为独立符号。
 * @param index 左括号的位置，调用方已确认此处为 SYMBOL 类型的左括号。
 * @return 与起始左括号匹配的右括号之后的位置，可能等于 tokens.size()。
 * @throws chat2Data::Chat2DataException 遍历到末尾仍找不到配对的右括号时抛 DB_INVALID_SQL。
 */
std::size_t afterParentheses(const std::vector<Token>& tokens, std::size_t index) {
    //1.从起始左括号向后扫描，记录尚未闭合的层数，内层括号必须先闭合
    int depth = 0;
    for (; index < tokens.size(); ++index) {
        if (isSymbol(tokens[index], "(")) {
            ++depth;
        } else if (isSymbol(tokens[index], ")") && --depth == 0) {
            //2.层数回到零，说明起始括号已经闭合，返回紧接着的片段位置
            return index + 1;
        }
    }

    //3.读到末尾仍未闭合，调用方无法确定后续主体的位置，按无效 SQL 处理
    throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
}

/**
 * @brief 跳过开头 WITH 定义的临时查询，找到真正执行的 SELECT、UPDATE 等主体操作的位置。
 * @param tokens scanSQL 拆分得到的片段列表。
 * @param cteNames 输出参数，追加 WITH 临时查询名并转为 ASCII 大写，供提取表名时排除这些名称。
 * @return 非 WITH 语句返回 0；WITH 语句返回全部临时查询定义之后的主体位置。
 * @throws chat2Data::Chat2DataException WITH 定义无法按当前规则读完时抛 DB_INVALID_SQL。
 * @note 只定位主体和收集名称，主体类型交给 typeAt 识别，完整语法仍由数据库检查。
 */
std::size_t findRoot(const std::vector<Token>& tokens, std::set<std::string>& cteNames) {
    //1.没有开头的 WITH 时，主体就在第一个片段，空列表也交给 typeAt 返回 UNKNOWN
    if (tokens.empty() || !isWord(tokens.front(), "WITH")) {
        return 0;
    }

    //2.跳过 WITH 和可选的 RECURSIVE，后者表示临时查询可以递归引用自身
    std::size_t index = 1;
    if (index < tokens.size() && isWord(tokens[index], "RECURSIVE")) {
        ++index;
    }
    while (index < tokens.size()) {
        //3.收集一个临时查询名，若后面有括号包住的列名列表，则整段跳过
        if (!isName(tokens[index])) {
            break;
        }
        cteNames.insert(upperASCII(tokens[index++]._value));
        if (index < tokens.size() && isSymbol(tokens[index], "(")) {
            index = afterParentheses(tokens, index);
        }

        //4.AS 连接临时查询名与查询内容，跳过 NOT/MATERIALIZED 这些是否预先保存查询结果的提示
        if (index >= tokens.size() || !isWord(tokens[index++], "AS")) {
            break;
        }
        if (index < tokens.size() && isWord(tokens[index], "NOT")) {
            ++index;
        }
        if (index < tokens.size() && isWord(tokens[index], "MATERIALIZED")) {
            ++index;
        }

        //5.查询内容必须用括号包住，整段跳过，避免把内部 SELECT 误认成外层主体
        if (index >= tokens.size() || !isSymbol(tokens[index], "(")) {
            break;
        }
        index = afterParentheses(tokens, index);

        //6.逗号后继续读取下一个临时查询；否则当前位置就是 WITH 之后的主体
        if (index < tokens.size() && isSymbol(tokens[index], ",")) {
            ++index;
        } else if (index < tokens.size()) {
            return index;
        }
    }

    //7.名称、AS、查询括号等结构缺失，或定义后没有后续片段，无法定位主体
    throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
}

/**
 * @brief 将主体位置的操作单词转换为 SQLType，供查询与修改分类及执行校验使用。
 * @param tokens scanSQL 拆分得到的片段列表。
 * @param root findRoot 返回的主体位置。
 * @return 支持的操作类型，DESCRIBE 统一返回 DESC；位置越界、不是普通单词或不支持时返回 UNKNOWN。
 */
SQLType typeAt(const std::vector<Token>& tokens, std::size_t root) {
    static const std::map<std::string, SQLType> TYPES = {
        {"SELECT", SQLType::SELECT}, {"SHOW", SQLType::SHOW}, {"DESC", SQLType::DESC},
        {"DESCRIBE", SQLType::DESC}, {"INSERT", SQLType::INSERT}, {"UPDATE", SQLType::UPDATE},
        {"DELETE", SQLType::DELETE}, {"REPLACE", SQLType::REPLACE}, {"TRUNCATE", SQLType::TRUNCATE},
        {"CREATE", SQLType::CREATE}, {"DROP", SQLType::DROP}, {"ALTER", SQLType::ALTER},
    };
    //1.主体必须存在且为普通单词，字符串和引号包住的名称不能作为操作关键字
    if (root >= tokens.size() || tokens[root]._type != TokenType::WORD) {
        return SQLType::UNKNOWN;
    }

    //2.按已经转为大写的单词查找类型，不支持的单词返回 UNKNOWN
    const auto found = TYPES.find(tokens[root]._value);
    return found == TYPES.end() ? SQLType::UNKNOWN : found->second;
}

/**
 * @brief 检查项目禁止的单词和连续片段组合，供 validate 拒绝危险模式。
 * @param tokens scanSQL 拆分得到的片段列表。
 * @return 命中任一固定模式返回 true，未命中返回 false；其他执行规则仍由 validate 检查。
 */
bool hasDanger(const std::vector<Token>& tokens) {
    static const std::set<std::string> FORBIDDEN = {
        "EXEC",
        "EXECUTE",
        "SCRIPT",
        "JAVASCRIPT",
        "EVAL",
        "SLEEP",
        "BENCHMARK",
        "LOAD_FILE",
        "LOAD_EXTENSION",
        "GET_LOCK",
        "RELEASE_LOCK",
        "ATTACH",
        "DETACH",
    };
    for (std::size_t index = 0; index < tokens.size(); ++index) {
        const auto& token = tokens[index];
        //1.检查禁止的普通单词，例如执行脚本、休眠或读取文件；字符串和引用名称不参与此项匹配
        if (token._type == TokenType::WORD && FORBIDDEN.count(token._value) != 0) {
            return true;
        }

        //2.检查两个连续片段，例如 DROP DATABASE、INTO OUTFILE 和变量赋值符号 :=
        if (index + 1 < tokens.size()) {
            const auto& next = tokens[index + 1];
            if ((isWord(token, "DROP") && (isWord(next, "DATABASE") || isWord(next, "SCHEMA")))
                || (isWord(token, "INTO") && (isWord(next, "OUTFILE") || isWord(next, "DUMPFILE")))
                || (isSymbol(token, ":") && isSymbol(next, "="))) {
                return true;
            }
        }

        //3.检查三个连续片段，拦截数字或字符串组成的 1=1，以及 UNION ALL SELECT
        if (index + 2 < tokens.size()) {
            const auto& middle = tokens[index + 1];
            const auto& last = tokens[index + 2];
            const bool literal = token._type == TokenType::NUMBER || token._type == TokenType::STRING;
            const bool lastLiteral = last._type == TokenType::NUMBER || last._type == TokenType::STRING;
            if ((literal && lastLiteral && token._value == "1" && last._value == "1" && isSymbol(middle, "="))
                || (isWord(token, "UNION") && isWord(middle, "ALL") && isWord(last, "SELECT"))) {
                return true;
            }
        }
    }
    return false;
}

/**
 * @brief 按项目统一规则检查表名、列名或数据库名的字符、长度和开头限制。
 * @param name 待检查的 UTF-8 名称，长度按解码后的字符数计算，最多 64 个字符。
 * @param chinese true 允许 U+4E00 至 U+9FFF 的常用汉字，false 仅允许规定的 ASCII 字符。
 * @param numericStart true 允许数字开头，false 禁止数字开头。
 * @return 合法返回 true；UTF-8 无效、为空、过长、字符不允许或点与连接符连续出现时返回 false。
 */
bool validIdentifier(const std::string& name, bool chinese, bool numericStart) {
    //1.把 UTF-8 字节串转换为 Unicode 字符，避免把一个汉字的多个字节算成多个字符
    std::u32string characters;
    try {
        // from_bytes 解码为 UTF-32；converted() 用于确认全部输入字节都已转换，解码失败会抛 range_error。
        std::wstring_convert<std::codecvt_utf8<char32_t>, char32_t> converter;
        characters = converter.from_bytes(name);
        if (converter.converted() != name.size()) {
            return false;
        }
    } catch (const std::range_error&) {
        return false;
    }

    //2.检查项目统一的 64 字符上限，并按调用方要求决定是否允许数字开头
    constexpr std::size_t MAX_IDENTIFIER_CHARACTERS = 64;
    if (characters.empty() || characters.size() > MAX_IDENTIFIER_CHARACTERS
        || (!numericStart && characters.front() >= U'0' && characters.front() <= U'9')) {
        return false;
    }

    //3.逐字符检查允许范围，点和连接符可以出现，但任意两个这类分隔符不能相邻
    bool previousSeparator = false;
    for (const auto character : characters) {
        const bool separator = character == U'.' || character == U'-';
        if (!((character >= U'a' && character <= U'z') || (character >= U'A' && character <= U'Z')
              || (character >= U'0' && character <= U'9') || character == U'_'
              || (chinese && character >= 0x4E00 && character <= 0x9FFF) || separator)
            || (separator && previousSeparator)) {
            return false;
        }
        previousSeparator = separator;
    }
    return true;
}

/**
 * @brief 从支持的查询和修改结构中提取实际引用的表名，供后续业务层检查表归属和访问权限。
 * @param tokens scanSQL 拆分得到的片段列表。
 * @param root findRoot 返回的主体操作位置。
 * @param type typeAt 识别出的主体操作类型。
 * @param cteNames WITH 定义的临时查询名，已转为 ASCII 大写；无库名前缀的同名引用不计入实际表。
 * @param dialect 当前数据库规则，用于识别 SQLite 查询列、索引等结构信息的元数据函数。
 * @return 按提取顺序去重的表名列表，保留名称大小写及库名前缀，排除临时查询名和支持的元数据函数。
 * @throws chat2Data::Chat2DataException 嵌套 WITH、表名缺失或非法、不支持的函数形式表来源等抛 DB_INVALID_SQL。
 */
std::vector<std::string> collectTables(const std::vector<Token>& tokens, std::size_t root,
                                     SQLType type, const std::set<std::string>& cteNames, const SQLDialect& dialect) {
    // 查询列、索引、外键等数据库结构的 SQLite 函数名单，函数名不能记作普通业务表名。
    // 名称统一大写以便比较；static 只初始化一次，const 表示后续调用不增删名单。
    static const std::set<std::string> SQLITE_METADATA_FUNCTIONS = {
        "PRAGMA_TABLE_INFO", "PRAGMA_TABLE_XINFO", "PRAGMA_INDEX_LIST", "PRAGMA_INDEX_INFO",
        "PRAGMA_INDEX_XINFO", "PRAGMA_FOREIGN_KEY_LIST", "PRAGMA_DATABASE_LIST",
    };
    std::vector<std::string> tables;
    // 每个括号层分别记录是否正在读取表列表、是否已出现 SELECT，避免把函数参数里的 FROM 当作表引用。
    std::map<int, bool> inTableList;
    std::set<int> queryDepths;
    int depth = 0;
    for (std::size_t index = 0; index < tokens.size(); ++index) {
        const auto& token = tokens[index];
        //1.跟踪当前括号层及查询范围，退出一层时清理该层状态，嵌套 WITH 当前直接拒绝
        if (isWord(token, "WITH") && index != 0) {
            // 嵌套 WITH 需要区分内外层同名临时查询，当前不支持，直接上报以避免遗漏真实表。
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
        }
        if (isSymbol(token, "(")) {
            ++depth;
            continue;
        }
        if (isSymbol(token, ")")) {
            queryDepths.erase(depth);
            inTableList.erase(depth--);
            continue;
        }
        if (isWord(token, "SELECT")) {
            queryDepths.insert(depth);
        }
        // 进入条件、赋值、分组等部分后，逗号不再表示当前层的下一张表。
        if (isWord(token, "WHERE") || isWord(token, "SET") || isWord(token, "VALUES")
            || isWord(token, "GROUP") || isWord(token, "ORDER") || isWord(token, "HAVING")
            || isWord(token, "LIMIT") || isWord(token, "UNION") || isWord(token, "RETURNING")
            || isWord(token, "WINDOW") || isWord(token, "EXCEPT") || isWord(token, "INTERSECT")) {
            inTableList[depth] = false;
        }

        //2.按主体类型识别表名入口，包括 FROM、JOIN、写入目标、结构变更目标和表列表中的逗号
        const bool ddl = type == SQLType::CREATE || type == SQLType::DROP || type == SQLType::ALTER;
        const bool fromClause = isWord(token, "FROM") && (depth == 0 || queryDepths.count(depth) != 0);
        bool tableStart = fromClause || (isWord(token, "JOIN") && inTableList[depth])
            || (index == root && (type == SQLType::UPDATE || type == SQLType::INSERT || type == SQLType::REPLACE))
            || ((type == SQLType::INSERT || type == SQLType::REPLACE) && isWord(token, "INTO"))
            || (ddl && depth == 0 && (isWord(token, "TABLE") || isWord(token, "VIEW")))
            || (type == SQLType::DELETE && isWord(token, "USING"))
            || (type == SQLType::TRUNCATE && index == root)
            || (type == SQLType::CREATE && depth == 0 && isWord(token, "LIKE"))
            || (ddl && isWord(token, "REFERENCES"))
            || (isSymbol(token, ",") && inTableList[depth]);
        if (type == SQLType::CREATE && isWord(token, "ON") && depth == 0) {
            tableStart = true;
        }
        if (type == SQLType::DESC && index == root) {
            tableStart = true;
        }
        // 重命名表时需要记录新表名；重命名列或索引时，后面的新名称不属于表名。
        if (type == SQLType::ALTER && depth == 0 && isWord(token, "RENAME") && index + 1 < tokens.size()) {
            tableStart = !(isWord(tokens[index + 1], "COLUMN") || isWord(tokens[index + 1], "INDEX")
                || isWord(tokens[index + 1], "KEY"));
        }
        if (!tableStart) {
            continue;
        }
        if (isWord(token, "FROM") || isWord(token, "JOIN") || index == root || isWord(token, "TABLE")) {
            inTableList[depth] = true;
        }

        //3.越过 OR IGNORE、IF NOT EXISTS、优先级等修饰词，找到实际名称的起点
        std::size_t next = index + 1;
        if (index == root && next + 1 < tokens.size() && isWord(tokens[next], "OR")
            && (isWord(tokens[next + 1], "ROLLBACK") || isWord(tokens[next + 1], "ABORT")
                || isWord(tokens[next + 1], "REPLACE") || isWord(tokens[next + 1], "FAIL")
                || isWord(tokens[next + 1], "IGNORE"))) {
            next += 2;
        }
        while (next < tokens.size() && (isWord(tokens[next], "IF") || isWord(tokens[next], "NOT")
               || isWord(tokens[next], "EXISTS") || isWord(tokens[next], "ONLY")
               || (index == root && (isWord(tokens[next], "LOW_PRIORITY") || isWord(tokens[next], "HIGH_PRIORITY")
                   || isWord(tokens[next], "DELAYED") || isWord(tokens[next], "IGNORE")
                   || isWord(tokens[next], "INTO")))
               || (type == SQLType::TRUNCATE && isWord(tokens[next], "TABLE"))
               || (type == SQLType::ALTER && isWord(token, "RENAME") && (isWord(tokens[next], "TO")
                   || isWord(tokens[next], "AS"))))) {
            ++next;
        }

        //4.子查询交给后续扫描提取内部表；括号包住的 JOIN 表组仍需从第一张表开始记录
        bool groupedTable = false;
        if (next < tokens.size() && isSymbol(tokens[next], "(")) {
            if (next + 1 < tokens.size() && (isWord(tokens[next + 1], "SELECT")
                || isWord(tokens[next + 1], "WITH"))) {
                continue;
            }
            // 括号包围的 JOIN 表组仍需记录第一张表，不把它误当作子查询。
            groupedTable = true;
            inTableList[depth + 1] = true;
            ++next;
        }
        if (next >= tokens.size() || !isName(tokens[next])) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
        }

        //5.逐段读取并校验名称，支持 db.table 等带点前缀的写法，保留各段原有大小写
        std::string name;
        bool qualified = false;
        do {
            const auto& part = tokens[next];
            const std::string value = part._type == TokenType::IDENTIFIER ? part._value : part._source;
            if (!SQLValidator::isValidTableName(value)) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
            }
            name += value;
            ++next;
            if (next >= tokens.size() || !isSymbol(tokens[next], ".")) {
                break;
            }
            qualified = true;
            name += '.';
            ++next;
            if (next >= tokens.size() || !isName(tokens[next])) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
            }
        } while (true);

        //6.区分表后的列名列表与函数调用，名单内 SQLite 结构查询函数不计入业务表，其他此类函数来源拒绝
        if (next < tokens.size() && isSymbol(tokens[next], "(") && !isWord(token, "TABLE")
            && !isWord(token, "REFERENCES") && !(type == SQLType::CREATE && isWord(token, "ON"))
            && !((type == SQLType::INSERT || type == SQLType::REPLACE)
                && (index == root || isWord(token, "INTO")))) {
            if (dialect._type == DBType::SQLITE && !qualified
                && SQLITE_METADATA_FUNCTIONS.count(upperASCII(name)) != 0) {
                // 例如 pragma_table_info('users') 的函数名不计入表列表，参数指向的表由元数据业务入口检查。
                index = next - 1;
                continue;
            }
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
        }

        //7.排除 WITH 定义的临时查询名，再按完整表名去重；带库名前缀的引用按实际表处理
        if ((qualified || cteNames.count(upperASCII(name)) == 0)
            && std::find(tables.begin(), tables.end(), name) == tables.end()) {
            tables.push_back(name);
        }
        // 普通名称已读完可以跳过；表组仍从左括号继续扫描，以更新层数并读取后续 JOIN。
        if (!groupedTable) {
            index = next - 1;
        }
    }
    return tables;
}

}  // namespace

SQLStatement SQLValidator::validate(const std::string& sql, const SQLDialect& dialect) {
    //1.拆分 SQL，要求最后一个片段为分号且前面没有其他独立分号，字符串内部的分号不参与判断
    const auto scan = scanSQL(sql, dialect);
    if (scan._tokens.empty() || !isSymbol(scan._tokens.back(), ";")) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
    }
    for (std::size_t index = 0; index + 1 < scan._tokens.size(); ++index) {
        if (isSymbol(scan._tokens[index], ";")) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
        }
    }
    //2.先检查禁止的普通单词和组合，命中则终止，不继续提取类型或交给驱动执行。
    if (hasDanger(scan._tokens)) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_DANGEROUS_SQL);
    }

    //3.定位 WITH 定义之后的主体并识别操作类型，同时保留临时查询名用于后面排除虚拟表引用
    std::set<std::string> cteNames;
    const auto root = findRoot(scan._tokens, cteNames);
    SQLStatement statement;
    statement._type = typeAt(scan._tokens, root);
    if (statement._type == SQLType::UNKNOWN) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
    }
    //4.结构操作只允许当前列出的表、索引、视图及建库目标，拒绝触发器等可执行结构。
    if (statement._type == SQLType::CREATE || statement._type == SQLType::DROP
        || statement._type == SQLType::ALTER) {
        std::size_t target = root + 1;
        if (target + 1 < scan._tokens.size() && isWord(scan._tokens[target], "OR")
            && isWord(scan._tokens[target + 1], "REPLACE")) {
            target += 2;
        }
        while (target < scan._tokens.size() && (isWord(scan._tokens[target], "TEMP")
               || isWord(scan._tokens[target], "TEMPORARY") || isWord(scan._tokens[target], "UNIQUE"))) {
            ++target;
        }
        if (target >= scan._tokens.size() || !(isWord(scan._tokens[target], "TABLE")
            || isWord(scan._tokens[target], "INDEX") || isWord(scan._tokens[target], "VIEW")
            || (statement._type == SQLType::CREATE && (isWord(scan._tokens[target], "DATABASE")
                || isWord(scan._tokens[target], "SCHEMA"))))) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
        }
    }
    //5.查询类 SELECT 进一步拒绝 INTO、FOR、LOCK，避免携带输出目标或加锁等额外行为。
    if (statement._type == SQLType::SELECT) {
        for (const auto& token : scan._tokens) {
            if (isWord(token, "INTO") || isWord(token, "FOR") || isWord(token, "LOCK")) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_DANGEROUS_SQL);
            }
        }
    }

    //6.去掉首尾空白并提取实际表名，返回同一份待执行文本，表副本归属和访问权限由业务层检查
    statement._sql = trim(scan._sql);
    statement._tables = collectTables(scan._tokens, root, statement._type, cteNames, dialect);
    return statement;
}

SQLType SQLValidator::getSQLType(const std::string& sql, const SQLDialect& dialect) {
    try {
        //1.扫描后定位主体，再查找操作类型，不执行 validate 的分号、危险模式和表引用检查
        const auto scan = scanSQL(sql, dialect);
        std::set<std::string> cteNames;
        return typeAt(scan._tokens, findRoot(scan._tokens, cteNames));
    } catch (const chat2Data::Chat2DataException&) {
        //2.本接口只做类型识别，扫描或 WITH 结构失败用 UNKNOWN 表示识别不到，不向外抛该项目异常。
        return SQLType::UNKNOWN;
    }
}

bool SQLValidator::isReadOnly(SQLType type) noexcept {
    return type == SQLType::SELECT || type == SQLType::SHOW || type == SQLType::DESC;
}

bool SQLValidator::isReadOnlySQL(const std::string& sql, const SQLDialect& dialect) {
    return isReadOnly(getSQLType(sql, dialect));
}

bool SQLValidator::isModifyingSQL(const std::string& sql, const SQLDialect& dialect) {
    const SQLType type = getSQLType(sql, dialect);
    return type != SQLType::UNKNOWN && !isReadOnly(type);
}

bool SQLValidator::isValidTableName(const std::string& name) { return validIdentifier(name, true, false); }
bool SQLValidator::isValidColumnName(const std::string& name) { return validIdentifier(name, true, false); }
bool SQLValidator::isValidDatabaseName(const std::string& name) { return validIdentifier(name, false, true); }

bool SQLValidator::containsDangerousKeywords(const std::string& sql, const SQLDialect& dialect) {
    try {
        //1.只对扫描后的片段检查固定模式，引号内部内容不会被拆成普通关键字
        return hasDanger(scanSQL(sql, dialect)._tokens);
    } catch (const chat2Data::Chat2DataException&) {
        //2.扫描失败也按需要拒绝的输入处理，不能把无法分析的内容报告为无危险模式。
        return true;
    }
}

bool SQLValidator::containsMultipleStatements(const std::string& sql, const SQLDialect& dialect) {
    try {
        //1.扫描后只检查独立分号，空白、注释和字符串内部的分号不会成为额外语句片段
        const auto scan = scanSQL(sql, dialect);
        bool ended = false;
        for (const auto& token : scan._tokens) {
            //2.前一个片段若已是分号，现在又读到任何片段就说明结束符后还有内容，不要求再遇到分号。
            if (ended) {
                return true;
            }
            // 当前分号只标记结束，等下一轮确认是否还有内容；正常的末尾分号不会直接返回 true。
            ended = isSymbol(token, ";");
        }
        return false;
    } catch (const chat2Data::Chat2DataException&) {
        //3.扫描失败不能证明只有一条可分析语句，因此同样返回需要拒绝的 true。
        return true;
    }
}

std::vector<std::string> SQLValidator::extractTableNames(const std::string& sql, const SQLDialect& dialect) {
    //1.扫描并定位主体，WITH 定义只跳过读取位置，完整片段仍保留供后续提取内部真实表
    const auto scan = scanSQL(sql, dialect);
    std::set<std::string> cteNames;
    const auto root = findRoot(scan._tokens, cteNames);
    const auto type = typeAt(scan._tokens, root);
    if (type == SQLType::UNKNOWN) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_SQL);
    }
    //2.复用表引用提取，排除 WITH 临时查询名和支持的 SQLite 结构查询函数。
    return collectTables(scan._tokens, root, type, cteNames, dialect);
}

std::string SQLValidator::trim(const std::string& sql) {
    std::size_t begin = 0;
    std::size_t end = sql.size();
    // 分别移动首尾边界，最后仅复制中间内容，不改变字符串内部的空白。
    while (begin < end && isSpace(sql[begin])) {
        ++begin;
    }
    while (end > begin && isSpace(sql[end - 1])) {
        --end;
    }
    return sql.substr(begin, end - begin);
}

std::string SQLValidator::removeComments(const std::string& sql, const SQLDialect& dialect) {
    return scanSQL(sql, dialect)._sql;
}

std::string SQLValidator::normalizeSQL(const std::string& sql, const SQLDialect& dialect) {
    return trim(removeComments(sql, dialect));
}

bool SQLValidator::isValidSQL(const std::string& sql, const SQLDialect& dialect) {
    try {
        //1.直接复用执行校验，通过后返回 true，避免维护另一套不同的有效性判断
        validate(sql, dialect);
        return true;
    } catch (const chat2Data::Chat2DataException&) {
        //2.把项目校验异常转换为 false，本接口不连接数据库，也不检查后端完整语法。
        return false;
    }
}

}  // namespace databaseService
