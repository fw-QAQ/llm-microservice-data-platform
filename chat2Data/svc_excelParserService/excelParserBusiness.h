#pragma once

#include <memory>
#include <string>
#include <vector>

#include "excelParseService.pb.h"

namespace excelParserService {

class ExcelParser;
class TemporaryExcelFile;

class ExcelParserBusiness {
public:
    /** @brief 创建内部解析器并保存临时目录配置；空目录使用系统临时目录，不连接 FastDFS。 */
    explicit ExcelParserBusiness(const std::string& tempDirectory = "");
    /** @brief 释放内部独占的解析器，须在所有业务调用结束后销毁。 */
    ~ExcelParserBusiness();

    /**
     * @brief 将文件服务提供的内容落到独占临时文件，读取全部 worksheet 名称后清理。
     * @param fdfsFileId 非空 FastDFS 存储 ID，仅作为关联标识，不执行下载或验证远端文件是否存在。
     * @param fileContent 非空 xlsx 原始二进制内容，文件服务负责取得内容并保证与 ID 一致。
     * @return 工作簿顺序中的 worksheet 名称。
     * @throws chat2Data::Chat2DataException 参数、临时文件操作或解析失败；异常路径自动清理临时文件。
     */
    std::vector<std::string> getWorksheets(const std::string& fdfsFileId, const std::string& fileContent) const;
    /**
     * @brief 将收到的内容保存到本机后解析，清理临时文件，再逐字段构造 RPC 结构。
     * @param fdfsFileId 与 getWorksheets 相同，不初始化或调用 FastDFS 客户端。
     * @param fileContent 与 getWorksheets 相同，支持二进制 NUL，不当作字符串路径处理。
     * @param worksheetNames 空列表解析全部，否则按请求顺序解析；约束由解析器统一检查。
     * @return 表名、列、数据及行列数；total_rows 不包含表头，原生单元格类型与列推断类型独立。
     * @throws chat2Data::Chat2DataException 参数、文件或工作表解析异常，不返回部分结果。
     */
    std::vector<chat2Data::excelParseService::WorksheetData> parseExcel(
        const std::string& fdfsFileId, const std::string& fileContent,
        const std::vector<std::string>& worksheetNames) const;

private:
    /** @brief 统一校验 ID 和内容并写入本机临时文件，返回独占清理句柄；写入失败抛项目异常。 */
    std::unique_ptr<TemporaryExcelFile> saveFile(
        const std::string& fdfsFileId, const std::string& fileContent) const;
    std::unique_ptr<ExcelParser> _excelParser;  // 构造时创建的独占解析器，覆盖本业务全部调用。
    std::string _tempDirectory;  // 管理者配置的临时根目录，空时使用系统临时目录。
};

}  // namespace excelParserService
