#pragma once

#include <string>
#include <vector>

namespace OpenXLSX {
class XLWorksheet;
}

/**
 * @brief 读取 .xlsx 工作表及表数据的静态工具类。
 *
 * 表数据按 A1 到 OpenXLSX 报告的最后一行、最后一列输出为 CSV，
 * 保留范围中的空行、空列。第一行保持原样，作为列头返回。
 * 数值使用原始值，布尔值输出 1/0，其余类型使用 OpenXLSX 的字符串转换。
 * 公式读取文件内缓存结果，日期输出 Excel 序列值。
 */
class ExcelParser {
public:
    ExcelParser() = delete;

    /**
     * @brief 按工作簿中的顺序获取所有 worksheet 的名称。
     * @param filePath 要读取的 .xlsx 文件路径，支持中文路径。
     * @return worksheet 名称列表，不包含图表工作表。
     * @throws std::invalid_argument 路径为空或扩展名不是 .xlsx。
     * @throws std::exception 文件不存在、损坏或 OpenXLSX 打开失败。
     */
    static std::vector<std::string> getWorksheetNames(const std::string& filePath);

    /**
     * @brief 将指定 worksheet 的完整矩形范围读取为 CSV 字符串。
     * @param filePath 要读取的 .xlsx 文件路径。
     * @param worksheetName 工作表名称，区分大小写。
     * @return ASCII 逗号分列、换行符分行的字符串，每行包含末尾换行。
     *         空单元格输出空字段，完全空表返回空字符串。
     *         含逗号、双引号或换行的字段按 CSV 规则转义。
     * @throws std::invalid_argument 文件路径无效或工作表名称为空。
     * @throws std::exception 文件或工作表无法读取、数值转换失败。
     */
    static std::string getWorksheetData(
        const std::string& filePath,
        const std::string& worksheetName);

    /**
     * @brief 解析已经打开的 worksheet，返回包括第一行列头在内的所有数据行。
     * @param worksheet 由调用方打开并持有的工作表对象，所属 XLDocument 在调用期间须有效。
     * @return 保留空行、空列并正确转义字段的 CSV 字符串，空表返回空字符串。
     *         行尾为换行符，单元格类型与 getWorksheetData 的转换规则相同。
     * @throws std::exception OpenXLSX 访问失败或数值转换失败。
     */
    static std::string getWorksheetRows(const OpenXLSX::XLWorksheet& worksheet);

    /**
     * @brief 使用 bite_scaffold 将工作表名称列表序列化为 JSON 数组。
     * @param worksheetNames 要序列化的工作表名称，空列表输出空数组。
     * @return UTF-8 JSON 数组字符串，可直接用于后续 HTTP 响应。
     * @throws std::runtime_error bite_scaffold 序列化失败。
     */
    static std::string serializeWorksheetNames(
        const std::vector<std::string>& worksheetNames);

    /**
     * @brief 使用 bite_scaffold 从 JSON 数组读取工作表名称列表。
     * @param jsonText JSON 字符串，顶层必须是仅包含字符串的数组。
     * @return 与 JSON 数组顺序一致的工作表名称列表。
     * @throws std::invalid_argument JSON 无效、顶层不是数组或元素不是字符串。
     */
    static std::vector<std::string> deserializeWorksheetNames(
        const std::string& jsonText);
};
