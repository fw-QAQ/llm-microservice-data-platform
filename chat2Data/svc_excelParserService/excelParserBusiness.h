#pragma once

#include <memory>
#include <string>
#include <vector>

#include "excelParseService.pb.h"

namespace excelParserService {

class ExcelParser;
struct WorksheetData;

class ExcelParserBusiness {
public:
    /** @brief 创建独占解析器并保存临时目录配置；FastDFS 客户端由服务器构建器提前初始化。 */
    explicit ExcelParserBusiness(const std::string& tempDirectory = "");
    /** @brief 释放内部独占的解析器，须在所有业务调用结束后销毁。 */
    ~ExcelParserBusiness();

    /**
     * @brief 从 FastDFS 下载到本机临时文件，读取全部 worksheet 名称并清理临时文件。
     * @param fdfsFileId 非空且不含 NUL 的 FastDFS 存储 ID，调用前须初始化本进程的 FastDFS 客户端。
     * @return 工作簿顺序中的 worksheet 名称。
     * @throws chat2Data::Chat2DataException 参数、临时文件操作或解析失败；异常路径自动清理临时文件。
     */
    std::vector<std::string> getWorksheets(const std::string& fdfsFileId) const;
    /**
     * @brief 从 FastDFS 下载一次，解析指定 worksheet 并清理，再组织 RPC 结构。
     * @param fdfsFileId 与 getWorksheets 相同。
     * @param worksheetNames 空列表解析全部，否则按请求顺序解析；约束由解析器统一检查。
     * @return 表名、列、数据及行列数；total_rows 不包含表头，原生单元格类型与列推断类型独立。
     * @throws chat2Data::Chat2DataException 参数、文件或工作表解析异常，不返回部分结果。
     */
    std::vector<chat2Data::excelParseService::WorksheetData> parseExcel(
        const std::string& fdfsFileId, const std::vector<std::string>& worksheetNames) const;

private:
    /** @brief 逐字段转换工作表，移动列名、类型及单元格字符串；传入结果的字符串会被移走。 */
    chat2Data::excelParseService::WorksheetData convertToProtoWorksheetData(WorksheetData& worksheet) const;
    std::unique_ptr<ExcelParser> _excelParser;  // 构造时创建的独占解析器，覆盖本业务全部调用。
    std::string _tempDirectory;  // 管理者配置的临时根目录，空时使用系统临时目录。
};

}  // namespace excelParserService
