#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace OpenXLSX {
class XLCellValue;
class XLDocument;
class XLWorksheet;
}

namespace excelParserService {

struct ColumnInfo {
    std::string _name;  // 清理并去重后的 UTF-8 列名。
    std::string _type;  // 采样推断的 TEXT、BIGINT、DOUBLE、BOOLEAN 或 DATE。
};

struct CellData {
    std::string _value;  // 单元格原值的字符串表示，文本保持原样，布尔值使用 0/1。
    std::string _type;  // 原生类型：Empty、Integer、Float、Boolean 或 String。
};

struct WorksheetData {
    std::string _name;  // 工作表原名。
    std::vector<ColumnInfo> _columns;  // 按 Excel 列顺序保存表头和推断类型。
    std::vector<std::vector<CellData>> _rows;  // 不含表头的数据行，行内单元格与 columns 一一对应。
};

/** @brief 无共享工作簿状态的解析器；每次调用独占文档，支持并发读取，调用前须初始化 bitelog。 */
class ExcelParser {
public:
    /**
     * @brief 获取工作簿顺序中的 worksheet 名称，不包含 chartsheet。
     * @param filePath 非空本地 .xlsx 路径，扩展名不区分大小写，支持中文路径。
     * @return 全部 worksheet 原名。
     * @throws chat2Data::Chat2DataException 参数无效、文件不可读或工作簿读取失败。
     */
    std::vector<std::string> getWorksheetNames(const std::string& filePath) const;

    /**
     * @brief 一次打开文件，读取指定工作表的表头、列类型和全部数据行。
     * @param filePath 与 getWorksheetNames 相同；由解析器统一校验，业务及 RPC 层不重复检查。
     * @param worksheetNames 空列表读取全部 worksheet；非空时按请求顺序读取，名称必须非空。
     * @return 解析结果；空表返回空列和空行，只有表头时返回列和零数据行。
     * @throws chat2Data::Chat2DataException 参数、打开文件、工作表不存在或解析失败；不返回部分结果。
     * @note 不修改源文件，调用期间文件须保持不变；保留范围内空行空列，公式读缓存，数值日期保留序列值。
     */
    std::vector<WorksheetData> getWorksheetData(
        const std::string& filePath, const std::vector<std::string>& worksheetNames) const;

private:
    /** @brief 统一检查两个文件入口的路径与扩展名；文件是否可打开交给 OpenXLSX。 */
    void validateFilePath(const std::string& filePath) const;

    /** @brief 统一校验路径和 ZIP 结构后只读打开，规避当前 OpenXLSX 在坏 ZIP 初始化失败时的缓冲泄漏。 */
    OpenXLSX::XLDocument openDocument(const std::string& filePath) const;

    /** @brief 顺序解析表头、全部数据行和前 100 行采样，工作表所属文档须在调用期间有效。 */
    WorksheetData parseWorksheet(const OpenXLSX::XLWorksheet& worksheet) const;

    /** @brief 第一行生成列名，空名使用 column_列号，清理后重名追加 _2、_3。 */
    std::vector<ColumnInfo> parseHeaders(const OpenXLSX::XLWorksheet& worksheet, std::size_t columnCount) const;

    /** @brief 保留英文字母、数字、下划线及中文，其余字符替换为 _，数字开头增加 col_。 */
    std::string normalizeColumnName(const std::string& name) const;

    /** @brief 一次读取每个数据单元格，统一调用 parseCell，保留范围内的空值与空行。 */
    std::vector<std::vector<CellData>> parseRows(
        const OpenXLSX::XLWorksheet& worksheet, std::size_t rowCount, std::size_t columnCount) const;

    /** @brief 统一转换表头和表数据的原生值；浮点数使用 double 的有效往返精度，不改变文本内容。 */
    CellData parseCell(OpenXLSX::XLCellValue value) const;

    /** @brief 复用已读取的前 100 行；忽略空值/N/A，最多者胜出，并列按 TEXT/DOUBLE/BIGINT/DATE/BOOLEAN。 */
    void inferColumnTypes(const std::vector<std::vector<CellData>>& rows, std::vector<ColumnInfo>& columns) const;

    /** @brief 原生数值直接分类；文本去除边界空白后按布尔、数值、日期、文本识别，忽略值返回空串。 */
    std::string detectCellType(const CellData& cell) const;

    /** @brief 检测已经去除边界空白的完整有限十进制数值，支持符号、小数及科学计数法。 */
    bool isNumber(const std::string& value) const;

    /** @brief 检测已经转为小写并去除边界空白的布尔词，包含 0/1、true/false、t/f、yes/no、y/n。 */
    bool isBoolean(const std::string& value) const;
    
    /** @brief 检测年/月/日或月/日/年及可选时分秒，支持 - / . 分隔，并检查闰年与实际日期范围。 */
    bool isDate(const std::string& value) const;
};

}  // namespace excelParserService
