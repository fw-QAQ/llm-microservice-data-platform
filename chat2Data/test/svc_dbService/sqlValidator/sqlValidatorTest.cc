#include <algorithm>
#include <set>

#include <gtest/gtest.h>

#include "sqlValidator.h"
#include "testSupport.h"

namespace databaseService {
namespace test {
namespace {

/** @brief 检查去注释与语句边界，预期字符串原文保留、注释用空格分隔，缺分号及未闭合结构等输入被拒绝。 */
TEST(SQLValidatorTest, NormalizationPreservesLiteralsAndSeparatesCommentedTokens) {
    //1.让注释紧贴 SELECT，字符串内部也放入分号与注释标记，确认只移除真正的 SQL 注释
    const auto result = SQLValidator::validate(" \n SELECT/*comment*/'a; -- /* b */' AS value; -- tail\n");
    EXPECT_EQ(result._sql, "SELECT 'a; -- /* b */' AS value;");
    EXPECT_EQ(result._type, SQLType::SELECT);

    //2.字符串内部的分号不算语句结束；独立分号后仍有片段，包括另一个分号，都按多语句输入处理。
    EXPECT_NO_THROW(SQLValidator::validate("SELECT 'a;b';"));
    expectError([] { SQLValidator::validate("SELECT 1; SELECT 2;"); }, chat2Data::ErrorCode::DB_INVALID_SQL);
    expectError([] { SQLValidator::validate("SELECT 1;;"); }, chat2Data::ErrorCode::DB_INVALID_SQL);

    //3.逐个构造缺分号、引号/注释/括号不闭合、可执行注释和空字符，预期项目校验均不通过。
    EXPECT_FALSE(SQLValidator::isValidSQL("SELECT 1"));
    EXPECT_FALSE(SQLValidator::isValidSQL("SELECT 'unterminated;"));
    EXPECT_FALSE(SQLValidator::isValidSQL("SELECT 1 /* unterminated"));
    EXPECT_FALSE(SQLValidator::isValidSQL("SELECT (1;"));
    EXPECT_FALSE(SQLValidator::isValidSQL("SELECT /*!50000 SLEEP(1) */ 1;"));
    EXPECT_FALSE(SQLValidator::isValidSQL(std::string("SELECT 1;\0DROP TABLE t;", 23)));
}

/** @brief 检查不同数据库的符号解释，预期 SQLite 的 --、方括号及 MySQL 的双引号模式按各自规则处理。 */
TEST(SQLValidatorTest, DialectsAgreeWithTheirQuoteAndCommentRules) {
    //1.同一段 --2 在 SQLite 中属于行注释，默认 MySQL 规则因减号后没有空白而保留
    SQLDialect sqlite;
    sqlite._type = DBType::SQLITE;
    sqlite._backslashEscapes = false;
    EXPECT_EQ(SQLValidator::normalizeSQL("SELECT 4--2;\n;", sqlite), "SELECT 4 \n;");
    EXPECT_EQ(SQLValidator::normalizeSQL("SELECT 4--2;"), "SELECT 4--2;");
    EXPECT_EQ(SQLValidator::normalizeSQL("SELECT 'a'';b';", sqlite), "SELECT 'a'';b';");
    EXPECT_EQ(SQLValidator::extractTableNames("SELECT * FROM [用户表];", sqlite),
              std::vector<std::string>({"用户表"}));

    //2.MySQL 开启 ANSI_QUOTES 后双引号包住名称，名称 SLEEP 及字符串中的危险文字不能误作操作关键字。
    SQLDialect ansi;
    ansi._ansiQuotes = true;
    EXPECT_NO_THROW(SQLValidator::validate("SELECT \"SLEEP\" FROM t;", ansi));
    EXPECT_TRUE(SQLValidator::isValidSQL("SELECT 'DROP DATABASE x; 1=1';"));
}

/** @brief 检查项目允许与禁止的操作范围，预期删除数据库和危险模式被拒绝，支持的表级增删改等操作可通过。 */
TEST(SQLValidatorTest, BlocksDatabaseDeletionAndDangerousExpressionsButAllowsTableChanges) {
    //1.准备固定危险模式与不支持的结构操作，逐项确认执行校验返回 false
    const std::vector<std::string> blocked = {
        "DROP DATABASE IF EXISTS test_db;", "drop schema test_db;", "SELECT SLEEP (1);",
        "SELECT LOAD_FILE('/etc/passwd');", "SELECT * FROM t INTO OUTFILE '/tmp/out';",
        "SELECT * FROM t WHERE id=1 OR '1' = '1';", "SELECT 1 UNION ALL SELECT 2;",
        "SELECT @x:=1;", "SELECT * FROM t FOR UPDATE;", "CREATE TRIGGER x;", "PRAGMA writable_schema=1;",
    };
    for (const auto& sql : blocked) {
        // SCOPED_TRACE 将当前 SQL 附到本轮失败信息，便于定位是哪一个样本不符合预期。
        SCOPED_TRACE(sql);
        EXPECT_FALSE(SQLValidator::isValidSQL(sql));
    }

    //2.准备允许的表级修改，既检查可以通过当前校验，也检查类型会被归为修改类。
    const std::vector<std::string> allowed = {
        "DELETE FROM work_copy;", "UPDATE work_copy SET value=2;", "DROP TABLE IF EXISTS work_copy;",
        "TRUNCATE TABLE work_copy;", "ALTER TABLE work_copy ADD value INT;",
        "CREATE TABLE work_copy (id BIGINT);", "INSERT INTO work_copy(id) VALUES (?);",
    };
    for (const auto& sql : allowed) {
        SCOPED_TRACE(sql);
        EXPECT_TRUE(SQLValidator::isValidSQL(sql));
        EXPECT_TRUE(SQLValidator::isModifyingSQL(sql));
    }
}

/** @brief 检查 WITH、连接、子查询和修改目标的表引用，预期收集真实表、排除临时查询名，并按外层主体分类。 */
TEST(SQLValidatorTest, ExtractsJoinsSubqueriesCtesAndCrudTargets) {
    //1.WITH 内部、JOIN 和子查询各放一张真实表，临时查询 selected 不应出现在结果表列表中
    const auto statement = SQLValidator::validate(
        "WITH selected AS (SELECT id FROM source_a) "
        "SELECT s.id FROM selected s JOIN db.source_b b ON s.id=b.id "
        "WHERE s.id IN (SELECT id FROM source_c);");
    EXPECT_EQ(statement._type, SQLType::SELECT);
    EXPECT_EQ(std::set<std::string>(statement._tables.begin(), statement._tables.end()),
              std::set<std::string>({"source_a", "db.source_b", "source_c"}));

    //2.分别检查写入目标与来源、更新/删除连接表，以及逗号分隔的多表列表。
    EXPECT_EQ(SQLValidator::extractTableNames("INSERT INTO destination SELECT * FROM source;"),
              std::vector<std::string>({"destination", "source"}));
    EXPECT_EQ(SQLValidator::extractTableNames("UPDATE left_copy a JOIN right_copy b ON a.id=b.id SET a.x=2;"),
              std::vector<std::string>({"left_copy", "right_copy"}));
    EXPECT_EQ(SQLValidator::extractTableNames("DELETE a FROM left_copy a JOIN right_copy b ON a.id=b.id;"),
              std::vector<std::string>({"left_copy", "right_copy"}));
    EXPECT_EQ(SQLValidator::extractTableNames("SELECT * FROM a, b, c;"),
              std::vector<std::string>({"a", "b", "c"}));

    //3.WITH 定义里虽然有 SELECT，最终主体是 UPDATE，类型应按外层操作返回。
    EXPECT_EQ(SQLValidator::getSQLType("WITH x AS (SELECT id FROM a) UPDATE b SET id=2;"), SQLType::UPDATE);
}

/** @brief 检查名称的字符和长度限制，预期支持合法中文名称，拒绝 SQL 片段、非法 UTF-8 与超过 64 字符的名称。 */
TEST(SQLValidatorTest, NamesUseCharacterCountsAndRejectSqlFragments) {
    //1.先验证合法名称，再检查数字开头列名、连续分隔符、引号、空白和夹带 SQL 等非法内容
    EXPECT_TRUE(SQLValidator::isValidTableName("用户_worksheet-1"));
    EXPECT_TRUE(SQLValidator::isValidColumnName("db.column"));
    EXPECT_FALSE(SQLValidator::isValidColumnName("1column"));
    EXPECT_FALSE(SQLValidator::isValidTableName("table--x"));
    EXPECT_FALSE(SQLValidator::isValidTableName("table..x"));
    EXPECT_FALSE(SQLValidator::isValidTableName("table;DROP"));
    EXPECT_FALSE(SQLValidator::isValidTableName("`table`"));
    EXPECT_FALSE(SQLValidator::isValidTableName("table name"));
    EXPECT_FALSE(SQLValidator::isValidTableName(std::string("\xff", 1)));

    //2.用多字节汉字构造 64 字符边界，证明限制按字符数计算，增加第 65 个字符后才拒绝。
    std::string name;
    for (int index = 0; index < 64; ++index) name += "中";
    EXPECT_TRUE(SQLValidator::isValidTableName(name));
    EXPECT_FALSE(SQLValidator::isValidTableName(name + "中"));
}

/** @brief 检查复制表、建索引、冲突处理和括号表组等写法，预期仅返回对应表名，不把索引名或函数参数当作表。 */
TEST(SQLValidatorTest, ExtractsCopyIndexConflictAndGroupedJoinTables) {
    //1.CREATE TABLE LIKE 同时引用目标和来源，CREATE INDEX 只提取 ON 后的所属表
    EXPECT_EQ(SQLValidator::validate("CREATE TABLE work_copy LIKE original;")._tables,
              std::vector<std::string>({"work_copy", "original"}));
    EXPECT_EQ(SQLValidator::validate("CREATE INDEX value_index ON work_copy(value);")._tables,
              std::vector<std::string>({"work_copy"}));

    //2.跳过 OR IGNORE 等冲突处理文字，正确识别 UPDATE 和 REPLACE 的目标表。
    EXPECT_EQ(SQLValidator::validate("UPDATE OR IGNORE work_copy SET id=3;")._tables,
              std::vector<std::string>({"work_copy"}));
    EXPECT_EQ(SQLValidator::validate("REPLACE work_copy(id) VALUES (3);")._tables,
              std::vector<std::string>({"work_copy"}));

    //3.括号包住的 JOIN 仍包含真实表；EXTRACT 的 FROM 属于函数参数，不能把 created_at 当作表。
    EXPECT_EQ(SQLValidator::validate("SELECT * FROM (a JOIN b ON a.id=b.id);")._tables,
              std::vector<std::string>({"a", "b"}));
    EXPECT_EQ(SQLValidator::validate("SELECT EXTRACT(DAY FROM created_at) FROM records;")._tables,
              std::vector<std::string>({"records"}));

    //4.重命名需记录旧表和新表，删除多张表需完整提取逗号分隔的全部名称。
    EXPECT_EQ(SQLValidator::validate("ALTER TABLE old_copy RENAME TO new_copy;")._tables,
              std::vector<std::string>({"old_copy", "new_copy"}));
    EXPECT_EQ(SQLValidator::validate("DROP TABLE a, b;")._tables, std::vector<std::string>({"a", "b"}));
}

/** @brief 改写只替换实际表引用和未使用别名的限定列，字符串及普通同名列保持原文。 */
TEST(SQLValidatorTest, RewritePreservesStringsColumnsAndAliases) {
    //1.普通列名与表名同名时不替换，单引号数据中的表名也不替换
    const std::string rewritten = SQLValidator::rewriteSQL(
        "UPDATE 商品 SET 商品 = '商品' WHERE 商品.价格 > 10;", {{"商品", "`商品_temp_1`"}}, SQLDialect());
    EXPECT_EQ(rewritten, "UPDATE `商品_temp_1` SET 商品 = '商品' WHERE `商品_temp_1`.价格 > 10;");
    //2.AS 明确声明的别名继续用于限定列，不能改成物理副表名
    const std::string aliased = SQLValidator::rewriteSQL(
        "UPDATE 商品 AS 商品 SET 价格 = 1 WHERE 商品.id = 1;", {{"商品", "`副表`"}}, SQLDialect());
    EXPECT_EQ(aliased, "UPDATE `副表` AS 商品 SET 价格 = 1 WHERE 商品.id = 1;");
}

/** @brief 区分 CREATE TABLE 与 CREATE INDEX，MySQL DROP INDEX 保留所属表，SQLite 可独立改写索引名。 */
TEST(SQLValidatorTest, ObjectKindsAndIndexTargetsRemainAvailableToBusiness) {
    //1.结构对象类型供业务层拒绝 AI 建表，同时保留索引创建能力
    const SQLStatement table = SQLValidator::validate("CREATE TABLE source(id INTEGER);");
    EXPECT_EQ(table._objectType, "TABLE");
    const SQLStatement index = SQLValidator::validate("CREATE UNIQUE INDEX idx ON source(id);");
    EXPECT_EQ(index._objectType, "INDEX");
    EXPECT_EQ(index._objectName, "idx");
    const SQLStatement dropped = SQLValidator::validate("DROP INDEX idx ON source;");
    EXPECT_EQ(dropped._tables, std::vector<std::string>{"source"});
    //2.SQLite 没有 ON 表名的 DROP INDEX 仍可改为本副表索引
    SQLDialect sqlite;
    sqlite._type = DBType::SQLITE;
    EXPECT_EQ(SQLValidator::rewriteSQL("DROP INDEX idx;", {}, sqlite, "\"idx_temp_1\""),
        "DROP INDEX \"idx_temp_1\";");
}

}  // namespace
}  // namespace test
}  // namespace databaseService
