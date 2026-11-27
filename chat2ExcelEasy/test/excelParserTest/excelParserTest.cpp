#include "execlParser.h"

#include <OpenXLSX/OpenXLSX.hpp>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

const std::string studentCsv =
    "姓名,年龄,性别,成绩\n"
    "张三,18,男,90\n"
    "李四,19,女,85\n"
    "王五,20,男,95\n"
    "张六,21,女,88\n"
    "王二,22,男,92\n"
    "赵三,23,女,88\n";

const std::string salesCsv =
    "商品,数量,单价,在售\n"
    "键盘,2,99.5,1\n"
    "鼠标,3,0.125,0\n";

/**
 * @brief 使用 OpenXLSX 生成的单、多工作表文件测试 ExcelParser。
 * 样例文件与测试源码位于同一目录，测试通过 CMake 指定的绝对路径读取，
 * 可从项目目录或 build 目录启动。
 */
class ExcelParserTest : public ::testing::Test {
protected:
    std::filesystem::path dataDirectory{EXCEL_PARSER_TEST_DATA_DIR};

    std::string singleFile() const {
        return (dataDirectory / "single_worksheet.xlsx").string();
    }

    std::string multipleFile() const {
        return (dataDirectory / "multiple_worksheets.xlsx").string();
    }

    void SetUp() override {
        ASSERT_TRUE(std::filesystem::is_regular_file(singleFile()));
        ASSERT_TRUE(std::filesystem::is_regular_file(multipleFile()));
    }

    static std::string readBytes(const std::string& filePath) {
        std::ifstream stream(filePath, std::ios::binary);
        if (!stream) {
            throw std::runtime_error("Cannot read sample workbook");
        }
        return {std::istreambuf_iterator<char>(stream),
                std::istreambuf_iterator<char>()};
    }
};

// 验证单工作表文件能返回唯一的中文表名。
TEST_F(ExcelParserTest, ReadsTheOnlyWorksheetName) {
    EXPECT_EQ(ExcelParser::getWorksheetNames(singleFile()),
              (std::vector<std::string>{"学生成绩"}));
}

// 验证多工作表的名称完整返回，并保持工作簿中的原始顺序。
TEST_F(ExcelParserTest, ReadsAllWorksheetNamesInWorkbookOrder) {
    const std::vector<std::string> expected{
        "说明", "销售数据", "Sparse", "特殊文本", "空表", "Types"};
    EXPECT_EQ(ExcelParser::getWorksheetNames(multipleFile()), expected);
}

// 验证学生成绩表的列头和全部六行数据均按预期输出为 CSV。
TEST_F(ExcelParserTest, ReadsAllStudentHeadersAndDataRows) {
    EXPECT_EQ(ExcelParser::getWorksheetData(singleFile(), "学生成绩"), studentCsv);
}

// 验证销售数据完整输出，且布尔值真、假分别转换为 1、0。
TEST_F(ExcelParserTest, ReadsSalesDataWithBooleanOneAndZero) {
    EXPECT_EQ(ExcelParser::getWorksheetData(multipleFile(), "销售数据"), salesCsv);
}

// 验证稀疏表中的空行、空单元格和行尾空列保留，输出始终为五列。
TEST_F(ExcelParserTest, PreservesSparseRowsAndAllFiveColumns) {
    EXPECT_EQ(ExcelParser::getWorksheetData(multipleFile(), "Sparse"),
              "head,,,,\n,,,,\n,,,,\n,,,,9\n");
}

// 验证字段中的逗号、双引号和换行按 CSV 规则转义，保留原始文本。
TEST_F(ExcelParserTest, EscapesCommasQuotesAndEmbeddedNewlines) {
    EXPECT_EQ(ExcelParser::getWorksheetData(multipleFile(), "特殊文本"),
              "\"姓名,备注\",\"引号\"\"\",\"换\n行\"\n张三,0,\n");
}

// 验证完全空白的工作表解析后返回空字符串。
TEST_F(ExcelParserTest, ReturnsAnEmptyStringForAnEmptyWorksheet) {
    EXPECT_TRUE(ExcelParser::getWorksheetData(multipleFile(), "空表").empty());
}

// 验证交替读取不同工作表时，各表内容相互独立，重复读取结果一致。
TEST_F(ExcelParserTest, ReadsEachWorksheetIndependently) {
    EXPECT_EQ(ExcelParser::getWorksheetData(multipleFile(), "说明"),
              "内容\nExcelParser 多工作表测试\n");
    EXPECT_EQ(ExcelParser::getWorksheetData(multipleFile(), "销售数据"), salesCsv);
    EXPECT_EQ(ExcelParser::getWorksheetData(multipleFile(), "说明"),
              "内容\nExcelParser 多工作表测试\n");
}

// 验证大整数精度、浮点小数、布尔值、Excel 错误文本和公式缓存值的转换结果。
TEST_F(ExcelParserTest, PreservesNumericValuesAndExcelErrorText) {
    const auto csv = ExcelParser::getWorksheetData(multipleFile(), "Types");
    std::istringstream row(csv);
    std::vector<std::string> fields;
    std::string field;
    while (std::getline(row, field, ',')) {
        fields.push_back(field);
    }

    ASSERT_EQ(fields.size(), 9u);
    EXPECT_EQ(fields[0], "9007199254740993");
    EXPECT_EQ(fields[1], "95.5");
    EXPECT_EQ(fields[2], "1");
    EXPECT_EQ(fields[3], "0");
    EXPECT_EQ(fields[4], "#NUM!");

    // 样例公式只在创建时写入，OpenXLSX 保存的默认缓存结果为 0。
    EXPECT_EQ(fields[5], "0");
    EXPECT_DOUBLE_EQ(std::stod(fields[6]), 0.1);
    EXPECT_DOUBLE_EQ(std::stod(fields[7]), 0.0000001);
    EXPECT_DOUBLE_EQ(std::stod(fields[8]), -0.125);
    ASSERT_FALSE(csv.empty());
    EXPECT_EQ(csv.back(), '\n');
}

// 验证直接传入调用方已打开的 worksheet 对象，也能获得完整表数据。
TEST_F(ExcelParserTest, ParsesAWorksheetObjectOwnedByTheCaller) {
    OpenXLSX::XLDocument document;
    ASSERT_NO_THROW(document.open(singleFile()));
    auto worksheet = document.workbook().worksheet("学生成绩");
    EXPECT_EQ(ExcelParser::getWorksheetRows(worksheet), studentCsv);
}

// 验证接收 worksheet 对象的方法能正确处理稀疏数据和空工作表。
TEST_F(ExcelParserTest, ParsesSparseAndEmptyWorksheetObjects) {
    OpenXLSX::XLDocument document;
    ASSERT_NO_THROW(document.open(multipleFile()));
    EXPECT_EQ(ExcelParser::getWorksheetRows(
                  document.workbook().worksheet("Sparse")),
              "head,,,,\n,,,,\n,,,,\n,,,,9\n");
    EXPECT_TRUE(ExcelParser::getWorksheetRows(
                    document.workbook().worksheet("空表")).empty());
}

// 验证文件路径为空时抛出 std::invalid_argument。
TEST_F(ExcelParserTest, RejectsAnEmptyFilePath) {
    EXPECT_THROW(ExcelParser::getWorksheetNames(""), std::invalid_argument);
}

// 验证工作表名称为空时抛出 std::invalid_argument。
TEST_F(ExcelParserTest, RejectsAnEmptyWorksheetName) {
    EXPECT_THROW(ExcelParser::getWorksheetData(singleFile(), ""),
                 std::invalid_argument);
}

// 验证指定不存在的工作表时通过异常报告读取失败。
TEST_F(ExcelParserTest, ReportsAMissingWorksheet) {
    EXPECT_THROW(ExcelParser::getWorksheetData(singleFile(), "不存在的工作表"),
                 std::exception);
}

// 验证读取表名和数据后，原始 Excel 文件的字节内容保持一致。
TEST_F(ExcelParserTest, KeepsTheOriginalWorkbookUnchanged) {
    const auto original = readBytes(multipleFile());
    static_cast<void>(ExcelParser::getWorksheetNames(multipleFile()));
    static_cast<void>(ExcelParser::getWorksheetData(multipleFile(), "销售数据"));
    static_cast<void>(ExcelParser::getWorksheetData(multipleFile(), "Sparse"));
    EXPECT_EQ(readBytes(multipleFile()), original);
}

} // namespace
