#include <cmath>
#include <limits>

#include <bite_scaffold/json_util.h>
#include <gtest/gtest.h>

#include "databaseSchema.h"
#include "testSupport.h"

namespace databaseService {
namespace test {
namespace {

/** @brief 检查连接配置的边界和选项，预期合法字段通过，非法端口、连接池范围、未知选项及路径被拒绝。 */
TEST(DatabaseSchemaTest, ConfigChecksRangesAndKnownOptions) {
    //1.从合法的 MySQL 配置开始，逐项构造错误，修改后恢复字段，避免前一项错误干扰后一项判断
    MySQLConfig config;
    config._user = "test";
    config._database = "test_db";
    ASSERT_TRUE(config.validConfig());
    config._port = 65536;
    EXPECT_FALSE(config.validConfig());
    config._port = 3306;
    config._minPoolSize = config._maxPoolSize + 1;
    EXPECT_FALSE(config.validConfig());
    config._minPoolSize = 1;
    EXPECT_TRUE(config.validConfig());

    //2.未知扩展项拒绝，已支持的压缩开关允许，基础连接配置无需证书字段。
    config._options["unknown"] = "1";
    EXPECT_FALSE(config.validConfig());
    config._options.clear();
    config._options["compress"] = "1";
    EXPECT_TRUE(config.validConfig());

    //3.SQLite 只校验路径文本，允许 :memory:，拒绝空路径和内部夹带空字符的路径。
    SQLiteConfig sqlite;
    EXPECT_FALSE(sqlite.validConfig());
    sqlite._filePath = ":memory:";
    EXPECT_TRUE(sqlite.validConfig());
    sqlite._filePath = std::string("bad\0path", 8);
    EXPECT_FALSE(sqlite.validConfig());
}

/** @brief 检查参数类型和转换边界，预期 NULL 与空串区分、字符串完整解析，越界或非有限值按约定处理。 */
TEST(DatabaseSchemaTest, ParamsPreserveTypesAndUseCompleteConversions) {
    //1.检查 NULL、空串、整数和字符串数值，带多余内容的字符串不能只解析有效前缀
    EXPECT_TRUE(PreparedParam().isNull());
    EXPECT_TRUE(PreparedParam(nullptr).isNull());
    EXPECT_FALSE(PreparedParam("").isNull());
    EXPECT_EQ(PreparedParam(42).getType(), ParamType::INT);
    EXPECT_EQ(PreparedParam(42).asInt(), 42);
    EXPECT_EQ(PreparedParam(" -42 ").asInt(), -42);
    EXPECT_EQ(PreparedParam("42oops").asInt(), 0);
    EXPECT_EQ(PreparedParam("9223372036854775808").asInt(), 0);
    EXPECT_EQ(PreparedParam("12.5").asDouble(), 12.5);
    EXPECT_EQ(PreparedParam("12.5x").asDouble(), 0.0);
    EXPECT_EQ(PreparedParam("nan").asDouble(), 0.0);

    //2.ldexp 精确构造 2^63，验证有符号整数上界不包含该值、下界允许 -2^63。
    EXPECT_EQ(PreparedParam(std::ldexp(1.0, 63)).asInt(), 0);
    EXPECT_EQ(PreparedParam(-std::ldexp(1.0, 63)).asInt(), std::numeric_limits<std::int64_t>::min());
    EXPECT_TRUE(PreparedParam(true).asBool());
    EXPECT_FALSE(PreparedParam("false").asBool());
    EXPECT_EQ(PreparedParam(true).asString(), "true");
    const std::string value("a\0b", 3);
    EXPECT_EQ(PreparedParam(value).asString(), value);

    //3.构造时不能保存的无符号整数和无穷值直接抛项目参数异常，不能截断后继续使用。
    expectError([] { PreparedParam value(std::numeric_limits<unsigned long long>::max()); },
                chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    expectError([] { PreparedParam value(std::numeric_limits<double>::infinity()); },
                chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
}

/** @brief 检查结果转 JSON 后的数据类型，预期 NULL、空串、数字文本和数值保持区别，结构错误有明确异常。 */
TEST(DatabaseSchemaTest, JsonPreservesNullNumbersStringsAndBooleans) {
    //1.构造包含全部支持类型的一行结果，数值 42 和字符串 "42" 分别放入不同列
    QueryResult result;
    result._success = true;
    result._columnNames = {"null", "empty", "number", "text", "bool", "double"};
    result._columnTypes = {"NULL", "TEXT", "BIGINT", "TEXT", "BOOLEAN", "DOUBLE"};
    result._rows.push_back({nullptr, "", 42, "42", true, 2.5});
    Json::Value json;
    std::string error;

    //2.序列化后再解析为 JSON 对象，检查输出类型和值，不能只比较外观相似的文本。
    ASSERT_TRUE(bitejson::unserialize(result.toJson(), &json, &error));
    EXPECT_TRUE(json["success"].isBool());
    EXPECT_TRUE(json["rows"][0][0].isNull());
    EXPECT_EQ(json["rows"][0][1].asString(), "");
    EXPECT_EQ(json["rows"][0][2].asInt64(), 42);
    EXPECT_TRUE(json["rows"][0][3].isString());
    EXPECT_TRUE(json["rows"][0][4].asBool());
    EXPECT_DOUBLE_EQ(json["rows"][0][5].asDouble(), 2.5);

    //3.只有一行时访问下标 1 应报越界；删除一个单元格后，列数不一致应拒绝序列化。
    expectError([&] { result.getRow(1); }, chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    result._rows[0].pop_back();
    expectError([&] { result.toJson(); }, chat2Data::ErrorCode::DB_JSON_ERROR);
}

/** @brief 检查数据库错误码 300 至 312 的登记，预期均归属 dbService 且具有可读错误说明。 */
TEST(DatabaseSchemaTest, DatabaseErrorsHaveDescriptions) {
    // 遍历当前数据库模块的错误码范围，防止新增或调整错误码时遗漏服务名和说明。
    for (int value = 300; value <= 312; ++value) {
        const auto code = static_cast<chat2Data::ErrorCode>(value);
        EXPECT_EQ(chat2Data::getServiceName(code), "dbService");
        EXPECT_NE(chat2Data::error2String(code), "未知错误");
    }
}

}  // namespace
}  // namespace test
}  // namespace databaseService
