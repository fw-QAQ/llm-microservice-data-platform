#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <vector>

#include <OpenXLSX/OpenXLSX.hpp>

#include "excelParser.h"
#include "testSupport.h"

namespace excelParserService {
namespace test {
namespace {

TEST_F(WorkbookTest, ListsWorksheetsInWorkbookOrderAndReadsOnlyRequestedSheets) {
    EXPECT_EQ(_parser->getWorksheetNames(_filePath), (std::vector<std::string>{"数据", "空表"}));
    const auto data = _parser->getWorksheetData(_filePath, {"空表", "数据"});
    ASSERT_EQ(data.size(), 2U);
    EXPECT_EQ(data[0]._name, "空表");
    EXPECT_TRUE(data[0]._columns.empty());
    EXPECT_TRUE(data[0]._rows.empty());
    EXPECT_EQ(data[1]._name, "数据");
    EXPECT_EQ(data[1]._rows.size(), 3U);
    EXPECT_EQ(_parser->getWorksheetData(_filePath, {}).size(), 2U);
}

TEST_F(WorkbookTest, ReadsNativeCellsAndInfersColumnTypesWithoutChangingText) {
    const auto data = _parser->getWorksheetData(_filePath, {"数据"});
    ASSERT_EQ(data.size(), 1U);
    const auto& sheet = data[0];
    ASSERT_EQ(sheet._columns.size(), 5U);
    EXPECT_EQ(sheet._columns[0]._type, "BIGINT");
    EXPECT_EQ(sheet._columns[1]._type, "DOUBLE");
    EXPECT_EQ(sheet._columns[2]._type, "BOOLEAN");
    EXPECT_EQ(sheet._columns[3]._type, "DATE");
    EXPECT_EQ(sheet._columns[4]._type, "TEXT");
    ASSERT_EQ(sheet._rows.size(), 3U);
    ASSERT_EQ(sheet._rows[0].size(), 5U);
    EXPECT_EQ(sheet._rows[0][0]._value, "1");
    EXPECT_EQ(sheet._rows[0][0]._type, "Integer");
    EXPECT_EQ(sheet._rows[0][1]._value, "1.25");
    EXPECT_EQ(sheet._rows[0][1]._type, "Float");
    EXPECT_EQ(sheet._rows[0][2]._value, "1");
    EXPECT_EQ(sheet._rows[1][2]._value, "0");
    EXPECT_EQ(sheet._rows[0][2]._type, "Boolean");
    EXPECT_EQ(sheet._rows[0][3]._type, "String");
    EXPECT_EQ(sheet._rows[0][4]._value, "中文,\"引号\"\n换行");
}

TEST_F(WorkbookTest, NormalizesUnicodeHeadersAndAvoidsCollisions) {
    OpenXLSX::XLDocument document;
    document.open(_filePath);
    auto sheet = document.workbook().worksheet("数据");
    const std::vector<std::string> headers = {"", "123价格", "a-b", "a b", "a_b_2", "中文🙂é", "𠀀"};
    for (std::size_t columnIndex = 0; columnIndex < headers.size(); ++columnIndex) {
        sheet.cell(1, static_cast<std::uint16_t>(columnIndex + 1)).value() = headers[columnIndex];
    }
    document.save();
    document.close();
    const auto data = _parser->getWorksheetData(_filePath, {"数据"});
    const std::vector<std::string> expected = {
        "column_1", "col_123价格", "a_b", "a_b_2", "a_b_2_2", "中文__", "𠀀"};
    ASSERT_EQ(data[0]._columns.size(), expected.size());
    for (std::size_t columnIndex = 0; columnIndex < expected.size(); ++columnIndex) {
        EXPECT_EQ(data[0]._columns[columnIndex]._name, expected[columnIndex]);
    }
}

// 末行和右侧列只有格式时不扩展数据范围，内部空行、空列和没有缓存值的公式仍须保留。
TEST_F(WorkbookTest, IgnoresTrailingFormattingOnly) {
    //1.把样式延伸到 Excel 的最后一行，真实数据只到第三行和第三列。
    OpenXLSX::XLDocument document;
    document.open(_filePath);
    OpenXLSX::XLWorksheet sheet = document.workbook().worksheet("空表");
    sheet.cell("A1").value() = "编号";
    sheet.cell("C3").formula() = "1+2";
    sheet.cell("J1").setCellFormat(0);
    sheet.cell("J1048576").setCellFormat(0);
    ASSERT_EQ(sheet.rowCount(), 1048576U);
    document.save();
    document.close();

    //2.检查重新打开文件后的解析结果，第一行作为表头，不计入数据行。
    const std::vector<WorksheetData> data = _parser->getWorksheetData(_filePath, {"空表"});
    ASSERT_EQ(data.size(), 1U);
    ASSERT_EQ(data[0]._columns.size(), 3U);
    ASSERT_EQ(data[0]._rows.size(), 2U);
    EXPECT_EQ(data[0]._columns[1]._name, "column_2");
    EXPECT_EQ(data[0]._rows[0][0]._type, "Empty");
}

TEST_F(WorkbookTest, PreservesSparseColumnsEmptyRowsAndInt64AndDoublePrecision) {
    OpenXLSX::XLDocument document;
    document.open(_filePath);
    auto workbook = document.workbook();
    workbook.addWorksheet("稀疏");
    auto sheet = workbook.worksheet("稀疏");
    sheet.cell("A1").value() = "整数";
    sheet.cell("C1").value() = "小数";
    sheet.cell("A2").value() = std::numeric_limits<std::int64_t>::max();
    const double preciseValue = 1.2345678901234567;
    sheet.cell("C2").value() = preciseValue;
    sheet.cell("D4").value() = "末列";
    document.save();
    document.close();
    const auto data = _parser->getWorksheetData(_filePath, {"稀疏"});
    ASSERT_EQ(data[0]._rows.size(), 3U);
    ASSERT_EQ(data[0]._columns.size(), 4U);
    EXPECT_EQ(data[0]._columns[1]._name, "column_2");
    EXPECT_EQ(data[0]._columns[3]._name, "column_4");
    EXPECT_EQ(data[0]._rows[0][0]._value, std::to_string(std::numeric_limits<std::int64_t>::max()));
    EXPECT_EQ(std::stod(data[0]._rows[0][2]._value), preciseValue);
    for (const auto& cell : data[0]._rows[1]) {
        EXPECT_EQ(cell._type, "Empty");
        EXPECT_TRUE(cell._value.empty());
    }
    EXPECT_EQ(data[0]._rows[2][3]._value, "末列");
}

TEST_F(WorkbookTest, SamplesOnlyFirstHundredDataRowsAndIgnoresMissingValues) {
    OpenXLSX::XLDocument document;
    document.open(_filePath);
    document.workbook().addWorksheet("采样");
    auto sheet = document.workbook().worksheet("采样");
    sheet.cell("A1").value() = "文本表头不参与";
    sheet.cell("B1").value() = "跳过空值";
    sheet.cell("C1").value() = "全部忽略";
    sheet.cell("D1").value() = "数字并列";
    sheet.cell("E1").value() = "文本并列";
    for (std::uint32_t row = 2; row <= 101; ++row) {
        sheet.cell(row, 1).value() = static_cast<std::int64_t>(row);
    }
    for (std::uint32_t row = 102; row <= 250; ++row) {
        sheet.cell(row, 1).value() = "后续文本不改变采样结果";
    }
    sheet.cell("B2").value() = " N/A ";
    sheet.cell("B3").value() = " \t ";
    sheet.cell("B4").value() = static_cast<std::int64_t>(7);
    sheet.cell("B102").value() = "不补采样";
    sheet.cell("C2").value().setError("#N/A");
    sheet.cell("C3").value() = "n/a";
    sheet.cell("D2").value() = static_cast<std::int64_t>(2);
    sheet.cell("D3").value() = 2.5;
    sheet.cell("E2").value() = static_cast<std::int64_t>(2);
    sheet.cell("E3").value() = "文本";
    document.save();
    document.close();
    const auto data = _parser->getWorksheetData(_filePath, {"采样"});
    EXPECT_EQ(data[0]._rows.size(), 249U);
    EXPECT_EQ(data[0]._columns[0]._type, "BIGINT");
    EXPECT_EQ(data[0]._columns[1]._type, "BIGINT");
    EXPECT_EQ(data[0]._columns[2]._type, "TEXT");
    EXPECT_EQ(data[0]._columns[3]._type, "DOUBLE");
    EXPECT_EQ(data[0]._columns[4]._type, "TEXT");
    EXPECT_EQ(data[0]._rows[0][1]._value, " N/A ");
}

TEST_F(WorkbookTest, DetectsTextBooleansBeforeNumbersAndRequiresWholeNumericValues) {
    const std::vector<std::string> booleans = {"true", "FALSE", "1", "0", "T", "f", "yes", "No", "Y", "n"};
    const std::vector<std::string> numbers = {" 12 ", "-2.5", "+3", ".5", "1.2e3", "\t-5.2E-3\n"};
    const std::vector<std::string> invalid = {"12abc", "1 2", "1.2.3", "NaN", "Inf", "1e309"};
    OpenXLSX::XLDocument document;
    document.open(_filePath);
    document.workbook().addWorksheet("文本识别");
    auto sheet = document.workbook().worksheet("文本识别");
    std::size_t columnIndex = 1;
    for (const auto& values : {booleans, numbers, invalid}) {
        for (const auto& value : values) {
            const auto column = static_cast<std::uint16_t>(columnIndex++);
            sheet.cell(1, column).value() = "值";
            sheet.cell(2, column).value() = value;
        }
    }
    document.save();
    document.close();
    const auto data = _parser->getWorksheetData(_filePath, {"文本识别"});
    for (std::size_t index = 0; index < columnIndex - 1; ++index) {
        SCOPED_TRACE(index);
        const std::string expected = index < booleans.size() ? "BOOLEAN"
            : index < booleans.size() + numbers.size() ? "DOUBLE" : "TEXT";
        EXPECT_EQ(data[0]._columns[index]._type, expected);
        EXPECT_EQ(data[0]._rows[0][index]._type, "String");
    }
    EXPECT_EQ(data[0]._rows[0][booleans.size()]._value, " 12 ");
}

TEST_F(WorkbookTest, ValidatesDateFormatsCalendarAndTimeRanges) {
    const std::vector<std::string> valid = {
        "2024-02-29", "2024/02/29", "02-29-2024", "02/29/2024", "2024.02.29", "02.29.2024",
        "2024-02-29 23:59:59", " 2024/2/29 ", "2000-02-29", "2024-02-29T00:00:00"};
    const std::vector<std::string> invalid = {
        "2023-02-29", "1900-02-29", "2024-04-31", "2024-13-01", "2024-00-01", "2024-01-00",
        "2024-02-29 24:00:00", "2024-02-29 23:60:00", "2024-02-29 23:59:60", "2024-02/29", "0000-01-01"};
    OpenXLSX::XLDocument document;
    document.open(_filePath);
    document.workbook().addWorksheet("日期验证");
    auto sheet = document.workbook().worksheet("日期验证");
    std::size_t columnIndex = 1;
    for (const auto& values : {valid, invalid}) {
        for (const auto& value : values) {
            const auto column = static_cast<std::uint16_t>(columnIndex++);
            sheet.cell(1, column).value() = "日期";
            sheet.cell(2, column).value() = value;
        }
    }
    document.save();
    document.close();
    const auto data = _parser->getWorksheetData(_filePath, {"日期验证"});
    for (std::size_t index = 0; index < columnIndex - 1; ++index) {
        SCOPED_TRACE(index);
        EXPECT_EQ(data[0]._columns[index]._type, index < valid.size() ? "DATE" : "TEXT");
    }
}

TEST_F(WorkbookTest, HandlesHeaderOnlySheetsAndCachedFormulaAndErrorCells) {
    OpenXLSX::XLDocument document;
    document.open(_filePath);
    document.workbook().addWorksheet("只有表头");
    auto headerOnly = document.workbook().worksheet("只有表头");
    headerOnly.cell("A1").value() = "列名";
    auto sheet = document.workbook().worksheet("数据");
    sheet.cell("A2").formula() = "1+2";
    sheet.cell("A2").value() = static_cast<std::int64_t>(3);
    sheet.cell("E2").value().setError("#DIV/0!");
    document.save();
    document.close();
    const auto data = _parser->getWorksheetData(_filePath, {"只有表头", "数据"});
    ASSERT_EQ(data[0]._columns.size(), 1U);
    EXPECT_EQ(data[0]._columns[0]._type, "TEXT");
    EXPECT_TRUE(data[0]._rows.empty());
    EXPECT_EQ(data[1]._rows[0][0]._value, "3");
    EXPECT_EQ(data[1]._rows[0][4]._type, "String");
    EXPECT_EQ(data[1]._rows[0][4]._value, "#DIV/0!");
}

TEST_F(WorkbookTest, ConvertsInvalidArgumentsAndBackendFailuresToProjectErrors) {
    expectError([&] { _parser->getWorksheetNames(""); }, chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
    expectError([&] { _parser->getWorksheetData("book.xls", {}); }, chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
    expectError([&] { _parser->getWorksheetData(_filePath, {""}); }, chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
    expectError([&] { _parser->getWorksheetNames(std::string("a\0.xlsx", 7)); },
        chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
    expectError([&] { _parser->getWorksheetData(_filePath, {"数据", "不存在"}); },
        chat2Data::ErrorCode::EXCEL_WORKSHEET_NOT_FOUND);
    expectError([&] { _parser->getWorksheetNames(_directory + "/missing.xlsx"); },
        chat2Data::ErrorCode::EXCEL_FILE_OPEN_ERROR);
    const std::string invalidPath = _directory + "/invalid.xlsx";
    std::ofstream(invalidPath) << "invalid zip";
    expectError([&] { _parser->getWorksheetData(invalidPath, {}); }, chat2Data::ErrorCode::EXCEL_FILE_OPEN_ERROR);
    expectError([&] { _parser->getWorksheetNames(invalidPath); }, chat2Data::ErrorCode::EXCEL_FILE_OPEN_ERROR);
    // 伪造 ZIP 开头仍须完整通过库的头部检查，不能只依赖 PK 签名避开后端的异常泄漏。
    std::ofstream(invalidPath, std::ios::binary) << std::string("PK\x03\x04", 4);
    expectError([&] { _parser->getWorksheetData(invalidPath, {}); }, chat2Data::ErrorCode::EXCEL_FILE_OPEN_ERROR);
}

TEST_F(WorkbookTest, ConvertsInvalidHeaderEncodingToParseError) {
    OpenXLSX::XLDocument document;
    document.open(_filePath);
    document.workbook().worksheet("数据").cell("A1").value() = std::string("\xC0\x80", 2);
    document.save();
    document.close();
    expectError([&] { _parser->getWorksheetData(_filePath, {"数据"}); }, chat2Data::ErrorCode::EXCEL_PARSE_ERROR);
}

TEST_F(WorkbookTest, ConcurrentCallsDoNotShareWorkbookStateOrModifyTheSource) {
    std::ifstream input(_filePath, std::ios::binary);
    const std::string before((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    std::vector<std::future<std::vector<WorksheetData>>> requests;
    for (int index = 0; index < 4; ++index) {
        requests.push_back(std::async(std::launch::async, [this] {
            return _parser->getWorksheetData(_filePath, {"数据"});
        }));
    }
    for (auto& request : requests) {
        const auto data = request.get();
        ASSERT_EQ(data.size(), 1U);
        EXPECT_EQ(data[0]._rows.size(), 3U);
        EXPECT_EQ(data[0]._columns[3]._type, "DATE");
    }
    std::ifstream afterInput(_filePath, std::ios::binary);
    const std::string after((std::istreambuf_iterator<char>(afterInput)), std::istreambuf_iterator<char>());
    EXPECT_EQ(before, after);
}

}  // namespace
}  // namespace test
}  // namespace excelParserService
