#include "execlParser.h"

#include <OpenXLSX/OpenXLSX.hpp>
#include <bite_scaffold/json_util.h>
#include <bite_scaffold/log.h>

#include <array>
#include <charconv>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <stdexcept>
#include <system_error>

namespace {

// 保留解析器直接调用的入口行为，初始化后统一通过脚手架日志宏记录。
void ensureLoggerInitialized() {
    static std::once_flag initFlag;
    std::call_once(initFlag, [] {
        if (!bitelog::g_logger) {
            bitelog::g_logger = spdlog::default_logger();
        }
    });
}

void validateFilePath(const std::string& filePath) {
    if (filePath.empty()) {
        throw std::invalid_argument("Excel file path cannot be empty");
    }
    std::filesystem::path path(filePath);
    std::string extension = path.extension().string();
    for (char& character : extension) {
        character = static_cast<char>(
            std::tolower(static_cast<unsigned char>(character)));
    }
    if (extension != ".xlsx") {
        throw std::invalid_argument("Only .xlsx files are supported: " + filePath);
    }
    if (!std::filesystem::is_regular_file(path)) {
        throw std::runtime_error("Excel file is not a regular file: " + filePath);
    }
}

// 保留原始数值；浮点数使用不受区域设置影响的最短十进制表示。
std::string cellValueToString(OpenXLSX::XLCellValue& value) {
    using OpenXLSX::XLValueType;
    switch (value.type()) {
    case XLValueType::Empty:
        return {};
    case XLValueType::Boolean:
        return value.get<bool>() ? "1" : "0";
    case XLValueType::Integer:
        return std::to_string(value.get<std::int64_t>());
    case XLValueType::Float: {
        std::array<char, 128> buffer{};
        auto result = std::to_chars(
            buffer.data(), buffer.data() + buffer.size(),
            value.get<double>(), std::chars_format::general);
        if (result.ec != std::errc{}) {
            throw std::runtime_error("Cannot convert an Excel floating-point value");
        }
        return std::string(buffer.data(), result.ptr);
    }
    default:
        // 字符串、Excel 错误值等类型使用 OpenXLSX 自带的字符串转换。
        return value.getString();
    }
}

// 转义会破坏列边界或记录边界的字符，字段内的双引号写为两个双引号。
void appendCsvField(std::string& output, const std::string& field) {
    if (field.find_first_of(",\"\r\n") == std::string::npos) {
        output += field;
        return;
    }
    output += '"';
    for (char character : field) {
        if (character == '"') {
            output += '"';
        }
        output += character;
    }
    output += '"';
}

} // namespace

std::vector<std::string> ExcelParser::getWorksheetNames(
    const std::string& filePath) {
    ensureLoggerInitialized();
    try {
        validateFilePath(filePath);
        OpenXLSX::XLDocument document;
        document.open(filePath);
        auto worksheetNames = document.workbook().worksheetNames();
        if (worksheetNames.empty()) {
            WRN("Excel workbook has no worksheets: {}", filePath);
        }
        return worksheetNames;
    } catch (const std::exception& error) {
        ERR(
            "Cannot list Excel worksheets in {}: {}", filePath, error.what());
        throw;
    }
}

std::string ExcelParser::getWorksheetData(
    const std::string& filePath,
    const std::string& worksheetName) {
    ensureLoggerInitialized();
    try {
        validateFilePath(filePath);
        if (worksheetName.empty()) {
            throw std::invalid_argument("Worksheet name cannot be empty");
        }

        OpenXLSX::XLDocument document;
        document.open(filePath);
        auto worksheet = document.workbook().worksheet(worksheetName);
        return getWorksheetRows(worksheet);
    } catch (const std::exception& error) {
        ERR(
            "Cannot read Excel worksheet {} [{}]: {}",
            filePath, worksheetName, error.what());
        throw;
    }
}

std::string ExcelParser::getWorksheetRows(
    const OpenXLSX::XLWorksheet& worksheet) {
    ensureLoggerInitialized();
    const std::string worksheetName = worksheet.name();
    try {
        const auto rowCount = worksheet.rowCount();
        const auto columnCount = worksheet.columnCount();
        if (rowCount == 0 || columnCount == 0) {
            WRN(
                "Excel worksheet is empty: [{}]", worksheetName);
            return {};
        }

        std::string output;
        std::size_t formulaCount = 0;
        std::size_t errorCount = 0;

        // 给每一行固定列数，避免稀疏单元格或行尾空白使 CSV 发生列错位。
        for (auto& row : worksheet.rows(1, rowCount)) {
            std::uint16_t columnIndex = 0;
            for (auto& cell : row.cells(columnCount)) {
                if (columnIndex++ != 0) {
                    output += ',';
                }
                OpenXLSX::XLCellValue value = cell.value();
                formulaCount += cell.hasFormula();
                errorCount += value.type() == OpenXLSX::XLValueType::Error;
                appendCsvField(output, cellValueToString(value));
            }
            output += '\n';
        }

        if (formulaCount != 0) {
            WRN(
                "Read {} formula cells using cached values: [{}]",
                formulaCount, worksheetName);
        }
        if (errorCount != 0) {
            WRN(
                "Preserved {} Excel error values: [{}]",
                errorCount, worksheetName);
        }
        return output;
    } catch (const std::exception& error) {
        ERR(
            "Cannot read Excel worksheet rows [{}]: {}",
            worksheetName, error.what());
        throw;
    }
}

std::string ExcelParser::serializeWorksheetNames(
    const std::vector<std::string>& worksheetNames) {
    ensureLoggerInitialized();
    try {
        Json::Value array(Json::arrayValue);
        for (const auto& worksheetName : worksheetNames) {
            array.append(worksheetName);
        }
        std::string jsonText;
        if (!bitejson::serialize(array, &jsonText)) {
            throw std::runtime_error("Cannot serialize worksheet names");
        }
        return jsonText;
    } catch (const std::exception& error) {
        ERR(
            "Cannot serialize Excel worksheet names: {}", error.what());
        throw;
    }
}

std::vector<std::string> ExcelParser::deserializeWorksheetNames(
    const std::string& jsonText) {
    ensureLoggerInitialized();
    try {
        Json::Value array;
        std::string error;
        if (!bitejson::unserialize(jsonText, &array, &error)) {
            throw std::invalid_argument("Invalid worksheet-name JSON: " + error);
        }
        if (!array.isArray()) {
            throw std::invalid_argument("Worksheet-name JSON must be an array");
        }
        std::vector<std::string> worksheetNames;
        worksheetNames.reserve(array.size());
        for (const auto& value : array) {
            if (!value.isString()) {
                throw std::invalid_argument("Every worksheet name must be a string");
            }
            worksheetNames.push_back(value.asString());
        }
        return worksheetNames;
    } catch (const std::exception& error) {
        ERR(
            "Cannot deserialize Excel worksheet names: {}", error.what());
        throw;
    }
}
