#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <codecvt>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <limits>
#include <locale>
#include <regex>
#include <set>
#include <sstream>
#include <utility>

#include <OpenXLSX/OpenXLSX.hpp>
#include <bite_scaffold/log.h>
#include <miniz.h>

#include "errorHandler.h"
#include "excelParser.h"

namespace excelParserService {

void ExcelParser::validateFilePath(const std::string& filePath) const {
    if (filePath.empty() || filePath.find('\0') != std::string::npos) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
    }
    std::string extension = std::filesystem::path(filePath).extension().string();
    for (char& character : extension) {
        character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    }
    if (extension != ".xlsx") {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
    }
}

OpenXLSX::XLDocument ExcelParser::openDocument(const std::string& filePath) const {
    //1.两个文件入口复用检查和打开流程，不在业务层及 RPC 层重复判断
    validateFilePath(filePath);
    // 当前 OpenXLSX 的 Zippy 后端在 ZIP 初始化失败前已分配整份文件缓冲，但失败时不释放。
    // 复用其 miniz 库先检查目录及条目头，函数内部回收 ZIP 句柄；只校验头部，不预先解压整本文件。
    mz_zip_error zipError = MZ_ZIP_NO_ERROR;
    if (!mz_zip_validate_file_archive(filePath.c_str(), MZ_ZIP_FLAG_VALIDATE_HEADERS_ONLY, &zipError)) {
        ERR("检查 Excel 压缩结构失败: file={}, reason={}", filePath, mz_zip_get_error_string(zipError));
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_FILE_OPEN_ERROR);
    }

    //2.文档独占自己的解压及 XML 状态，调用方以移动语义接收，失败时转换为项目异常
    OpenXLSX::XLDocument document;
    try {
        document.open(filePath);
    } catch (const std::exception& error) {
        ERR("打开 Excel 失败: file={}, reason={}", filePath, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_FILE_OPEN_ERROR);
    }
    return document;
}

std::vector<std::string> ExcelParser::getWorksheetNames(const std::string& filePath) const {
    //1.文档打开和异常处理统一复用，返回时自动关闭，不调用 save
    auto document = openDocument(filePath);

    //2.只读 worksheet 名称
    try {
        auto worksheetNames = document.workbook().worksheetNames();
        INF("获取 Excel 工作表: file={}, count={}", filePath, worksheetNames.size());
        return worksheetNames;
    } catch (const std::exception& error) {
        ERR("读取 Excel 工作表列表失败: file={}, reason={}", filePath, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_PARSE_ERROR);
    }
}

std::vector<WorksheetData> ExcelParser::getWorksheetData(
    const std::string& filePath, const std::vector<std::string>& worksheetNames) const {
    //1.工作表名称只在此入口检查一次；路径和打开流程交给公共方法
    for (const auto& name : worksheetNames) {
        if (name.empty() || name.find('\0') != std::string::npos) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
        }
    }
    auto document = openDocument(filePath);

    try {
        //2.所有工作表共享本次局部文档；先确认名称全部存在，再读取数据
        auto workbook = document.workbook();
        const auto names = worksheetNames.empty() ? workbook.worksheetNames() : worksheetNames;
        for (const auto& name : names) {
            if (!workbook.worksheetExists(name)) {
                WRN("Excel 工作表不存在: file={}, worksheet={}", filePath, name);
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_WORKSHEET_NOT_FOUND);
            }
        }

        //3.按请求顺序解析，异常时整个局部结果释放，不向调用方返回半份数据
        std::vector<WorksheetData> worksheets;
        worksheets.reserve(names.size());
        for (const auto& name : names) {
            worksheets.push_back(parseWorksheet(workbook.worksheet(name)));
        }
        INF("Excel 解析完成: file={}, worksheets={}", filePath, worksheets.size());
        return worksheets;
    } catch (const chat2Data::Chat2DataException&) {
        throw;
    } catch (const std::exception& error) {
        ERR("解析 Excel 失败: file={}, reason={}", filePath, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_PARSE_ERROR);
    }
}

WorksheetData ExcelParser::parseWorksheet(const OpenXLSX::XLWorksheet& worksheet) const {
    //1.只让有值或有公式的单元格决定数据范围。末行只有格式时，rowCount() 也可能达到 1048576。
    // 从下往上查找，第一次找到数据就确定末行。之后只需检查已知范围右边的列。
    WorksheetData worksheetData;
    worksheetData._name = worksheet.name();
    std::uint32_t rowCount = 0;
    std::uint16_t columnCount = 0;
    OpenXLSX::XLRowRange rows = worksheet.rows();
    const OpenXLSX::XLRowReverseIterator end = rows.rend();
    for (OpenXLSX::XLRowReverseIterator row = rows.rbegin(); row != end; ++row) {
        // 先确认行存在，再访问它。直接解引用会让 OpenXLSX 为原本不存在的空行创建节点。
        if (!row.rowExists()) {
            continue;
        }
        for (std::uint16_t column = row->cellCount(); column > columnCount; --column) {
            const OpenXLSX::XLCell cell = row->findCell(column);
            if (cell && (cell.hasFormula() || cell.value().type() != OpenXLSX::XLValueType::Empty)) {
                if (rowCount == 0) {
                    rowCount = row.rowNumber();
                }
                columnCount = column;
                break;
            }
        }
    }
    if (rowCount == 0 || columnCount == 0) {
        return worksheetData;
    }

    //2.先读取原值，再复用同一份单元格结果采样，避免类型分析重复访问 XML 或转换数值
    worksheetData._columns = parseHeaders(worksheet, columnCount);
    worksheetData._rows = parseRows(worksheet, rowCount, columnCount);
    inferColumnTypes(worksheetData._rows, worksheetData._columns);
    DBG("工作表解析完成: worksheet={}, rows={}, columns={}", worksheetData._name,
        worksheetData._rows.size(), worksheetData._columns.size());
    return worksheetData;
}

std::vector<ColumnInfo> ExcelParser::parseHeaders(
    const OpenXLSX::XLWorksheet& worksheet, std::size_t columnCount) const {
    std::vector<ColumnInfo> columns;
    std::set<std::string> usedNames;
    columns.reserve(columnCount);
    for (std::size_t columnIndex = 1; columnIndex <= columnCount; ++columnIndex) {
        //1.表头和数据复用相同的原生值转换，中文按 UTF-8 字符清理
        const CellData header = parseCell(worksheet.cell(1, static_cast<std::uint16_t>(columnIndex)).value());
        const std::string originalName = header._value.empty()
            ? "column_" + std::to_string(columnIndex) : header._value;
        const std::string baseName = normalizeColumnName(originalName);
        std::string columnName = baseName;
        std::size_t suffix = 2;
        while (!usedNames.insert(columnName).second) {
            columnName = baseName + "_" + std::to_string(suffix++);
        }

        //2.列类型由后续采样填充；没有数据时保留 TEXT
        ColumnInfo columnInfo;
        columnInfo._name = columnName;
        columnInfo._type = "TEXT";
        columns.push_back(std::move(columnInfo));
    }
    return columns;
}

std::string ExcelParser::normalizeColumnName(const std::string& name) const {
    //1.按 Unicode 码点处理，避免把一个中文字符的多个 UTF-8 字节分别替换
    // codecvt_utf8 在项目现有 C++17 标准下可用；转换失败由解析入口归类为解析错误。
    std::wstring_convert<std::codecvt_utf8<char32_t>, char32_t> converter;
    const std::u32string characters = converter.from_bytes(name);
    std::u32string normalized;
    for (char32_t character : characters) {
        const bool ascii = (character >= U'a' && character <= U'z')
            || (character >= U'A' && character <= U'Z') || (character >= U'0' && character <= U'9')
            || character == U'_';
        // CJK 基本、兼容、扩展 A~F/I 及扩展 G/H 的汉字范围。
        const bool chinese = (character >= 0x3400 && character <= 0x4DBF)
            || (character >= 0x4E00 && character <= 0x9FFF) || (character >= 0xF900 && character <= 0xFAFF)
            || (character >= 0x20000 && character <= 0x2EE5F) || (character >= 0x30000 && character <= 0x323AF);
        //如果不符合上面的就直接转换成_
            normalized += ascii || chinese ? character : U'_';
    }

    //2.数字开头时增加固定前缀，其余非法字符已经替换为下划线
    std::string result = converter.to_bytes(normalized);
    if (!result.empty() && result.front() >= '0' && result.front() <= '9') {
        result = "col_" + result;
    }
    return result;
}

std::vector<std::vector<CellData>> ExcelParser::parseRows(
    const OpenXLSX::XLWorksheet& worksheet, std::size_t rowCount, std::size_t columnCount) const {
    std::vector<std::vector<CellData>> rows;
    if (rowCount <= 1) {
        return rows;
    }
    rows.reserve(rowCount - 1);
    // rows 的端点均为包含关系，第二行开始排除表头；cells 固定列数以保留稀疏单元格的位置。
    for (auto& row : worksheet.rows(2, static_cast<std::uint32_t>(rowCount))) {
        std::vector<CellData> cells;
        cells.reserve(columnCount);
        for (auto& cell : row.cells(static_cast<std::uint16_t>(columnCount))) {
            cells.push_back(parseCell(cell.value()));
        }
        rows.push_back(std::move(cells));
    }
    return rows;
}

CellData ExcelParser::parseCell(OpenXLSX::XLCellValue value) const {
    CellData cellData;
    switch (value.type()) {
    case OpenXLSX::XLValueType::Empty:
        cellData._type = "Empty";
        break;
    case OpenXLSX::XLValueType::Integer:
        cellData._value = std::to_string(value.get<std::int64_t>());
        cellData._type = "Integer";
        break;
    case OpenXLSX::XLValueType::Float: {
        // max_digits10 保留 double 往返精度，classic 固定小数点，不依赖进程的区域设置。
        std::ostringstream output;
        output.imbue(std::locale::classic());
        output << std::setprecision(std::numeric_limits<double>::max_digits10) << value.get<double>();
        cellData._value = output.str();
        cellData._type = "Float";
        break;
    }
    case OpenXLSX::XLValueType::Boolean:
        cellData._value = value.get<bool>() ? "1" : "0";
        cellData._type = "Boolean";
        break;
    default:
        cellData._value = value.getString();
        cellData._type = "String";
        break;
    }
    return cellData;
}

void ExcelParser::inferColumnTypes(
    const std::vector<std::vector<CellData>>& rows, std::vector<ColumnInfo>& columns) const {
    static const std::array<std::string, 5> TYPE_PRIORITY = {{"TEXT", "DOUBLE", "BIGINT", "DATE", "BOOLEAN"}};
    static constexpr std::size_t SAMPLE_ROW_COUNT = 100;
    const std::size_t sampleRows = std::min(rows.size(), SAMPLE_ROW_COUNT);
    for (std::size_t columnIndex = 0; columnIndex < columns.size(); ++columnIndex) {
        //1.只统计前 100 个物理数据行，空值不计数，也不向后补采样
        std::array<std::size_t, 5> counts = {{0, 0, 0, 0, 0}};
        for (std::size_t rowIndex = 0; rowIndex < sampleRows; ++rowIndex) {
            const std::string type = detectCellType(rows[rowIndex][columnIndex]);
            for (std::size_t typeIndex = 0; typeIndex < TYPE_PRIORITY.size(); ++typeIndex) {
                if (type == TYPE_PRIORITY[typeIndex]) {
                    ++counts[typeIndex];
                    break;
                }
            }
        }

        //2.只在数量严格增加时替换，固定优先级决定并列；全部为零时得到 TEXT
        std::size_t selected = 0;
        for (std::size_t typeIndex = 1; typeIndex < counts.size(); ++typeIndex) {
            if (counts[typeIndex] > counts[selected]) {
                selected = typeIndex;
            }
        }
        //把最后得到的数据传出去
        columns[columnIndex]._type = TYPE_PRIORITY[selected];
    }
}

std::string ExcelParser::detectCellType(const CellData& cell) const {
    //1.原生类型优先，数值 0/1 保持 BIGINT，只有字符串 0/1 参与布尔词识别
    if (cell._type == "Empty") {
        return {};
    }
    if (cell._type == "Integer") {
        return "BIGINT";
    }
    if (cell._type == "Float") {
        return "DOUBLE";
    }
    if (cell._type == "Boolean") {
        return "BOOLEAN";
    }

    //2.只对检测副本去除空白，原始返回值不做 trim 或大小写转换
    static const std::string WHITESPACE = " \t\r\n\f\v";
    const std::size_t first = cell._value.find_first_not_of(WHITESPACE);
    if (first == std::string::npos) {
        return {};
    }
    const std::size_t last = cell._value.find_last_not_of(WHITESPACE);
    std::string value = cell._value.substr(first, last - first + 1);
    for (char& character : value) {
        character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    }
    if (value == "n/a" || value == "#n/a") {
        return {};
    }
    if (isBoolean(value)) {
        return "BOOLEAN";
    }
    if (isNumber(value)) {
        return "DOUBLE";
    }
    if (isDate(value)) {
        return "DATE";
    }
    return "TEXT";
}

bool ExcelParser::isNumber(const std::string& value) const {
    std::istringstream input(value);
    input.imbue(std::locale::classic());
    double number = 0;
    input >> std::noskipws >> number;
    // noskipws 禁止跳过内部空白，eof 要求完整消费，排除 12abc、1 2、NaN、Inf 及溢出。
    return !input.fail() && input.eof() && std::isfinite(number);
}

bool ExcelParser::isBoolean(const std::string& value) const {
    return value == "true" || value == "false" || value == "1" || value == "0"
        || value == "t" || value == "f" || value == "yes" || value == "no" || value == "y" || value == "n";
}

bool ExcelParser::isDate(const std::string& value) const {
    //1.两种顺序分别匹配，相同分隔符由反向引用约束；时间允许空格或 ISO 的 t 分隔
    static const std::regex YEAR_FIRST(
        "^([0-9]{4})([-/.])([0-9]{1,2})\\2([0-9]{1,2})([ t]([0-9]{2}):([0-9]{2}):([0-9]{2}))?$");
    static const std::regex MONTH_FIRST(
        "^([0-9]{1,2})([-/.])([0-9]{1,2})\\2([0-9]{4})([ t]([0-9]{2}):([0-9]{2}):([0-9]{2}))?$");
    std::smatch parts;
    int year = 0;
    int month = 0;
    int day = 0;
    if (std::regex_match(value, parts, YEAR_FIRST)) {
        year = std::stoi(parts[1].str());
        month = std::stoi(parts[3].str());
        day = std::stoi(parts[4].str());
    } else if (std::regex_match(value, parts, MONTH_FIRST)) {
        month = std::stoi(parts[1].str());
        day = std::stoi(parts[3].str());
        year = std::stoi(parts[4].str());
    } else {
        return false;
    }

    //2.正则只确认格式，日历范围单独检查，避免 2023-02-29 等无效日期被接受
    static const std::array<int, 12> DAYS_IN_MONTH = {{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31}};
    if (year < 1 || month < 1 || month > static_cast<int>(DAYS_IN_MONTH.size()) || day < 1) {
        return false;
    }
    int maxDay = DAYS_IN_MONTH[static_cast<std::size_t>(month - 1)];
    if (month == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0)) {
        ++maxDay;
    }
    if (day > maxDay) {
        return false;
    }
    return !parts[5].matched
        || (std::stoi(parts[6].str()) < 24 && std::stoi(parts[7].str()) < 60 && std::stoi(parts[8].str()) < 60);
}

}  // namespace excelParserService
