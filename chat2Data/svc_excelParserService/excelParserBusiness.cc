#include <cstdint>
#include <fstream>
#include <utility>

#include <bite_scaffold/log.h>

#include "errorHandler.h"
#include "excelParser.h"
#include "excelParserBusiness.h"
#include "temporaryExcelFile.h"

namespace excelParserService {

ExcelParserBusiness::ExcelParserBusiness(const std::string& tempDirectory)
    : _excelParser(std::make_unique<ExcelParser>()), _tempDirectory(tempDirectory) {
}

ExcelParserBusiness::~ExcelParserBusiness() = default;

std::vector<std::string> ExcelParserBusiness::getWorksheets(
    const std::string& fdfsFileId, const std::string& fileContent) const {
    //1.文件服务负责取得内容，本业务只保存本机临时文件，不依赖调用方的磁盘路径
    auto localFile = saveFile(fdfsFileId, fileContent);
    auto names = _excelParser->getWorksheetNames(localFile->getPath());

    //2.成功时显式清理并报告清理故障，解析异常时由句柄析构自动清理
    localFile->remove();
    INF("读取工作表列表完成: fileId={}, count={}", fdfsFileId, names.size());
    return names;
}

std::vector<chat2Data::excelParseService::WorksheetData> ExcelParserBusiness::parseExcel(
    const std::string& fdfsFileId, const std::string& fileContent,
    const std::vector<std::string>& worksheetNames) const {
    //1.复用二进制保存方法，再调用已有本地解析器，取得结果后及时回收临时文件
    auto localFile = saveFile(fdfsFileId, fileContent);
    auto worksheets = _excelParser->getWorksheetData(localFile->getPath(), worksheetNames);
    localFile->remove();
    std::vector<chat2Data::excelParseService::WorksheetData> result;
    result.reserve(worksheets.size());

    for (auto& worksheet : worksheets) {
        //2.先声明协议对象再逐字段赋值，行数排除表头；XLSX 行列上限均在 int32 范围内
        chat2Data::excelParseService::WorksheetData worksheetData;
        worksheetData.set_name(std::move(worksheet._name));
        worksheetData.set_total_rows(static_cast<std::int32_t>(worksheet._rows.size()));
        worksheetData.set_total_cols(static_cast<std::int32_t>(worksheet._columns.size()));
        for (auto& column : worksheet._columns) {
            auto& columnInfo = *worksheetData.add_columns();
            columnInfo.set_name(std::move(column._name));
            columnInfo.set_type(std::move(column._type));
        }
        for (auto& row : worksheet._rows) {
            auto& rowData = *worksheetData.add_rows();
            for (auto& cell : row) {
                auto& cellData = *rowData.add_cells();
                // 原始字符串移入 Proto，避免大表转换时再次复制全部文本。
                cellData.set_value(std::move(cell._value));
                cellData.set_type(std::move(cell._type));
            }
        }
        result.push_back(std::move(worksheetData));
    }
    return result;
}

std::unique_ptr<TemporaryExcelFile> ExcelParserBusiness::saveFile(
    const std::string& fdfsFileId, const std::string& fileContent) const {
    //1.同一请求的业务字段只在这里检查；ID 仅用于关联，绝不拼接为本机文件路径
    if (fdfsFileId.empty() || fdfsFileId.find('\0') != std::string::npos || fileContent.empty()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
    }

    //2.句柄先构造成功再写入，打开、写入或后续解析失败都会自动清理本请求目录
    auto localFile = std::make_unique<TemporaryExcelFile>(_tempDirectory);
    std::ofstream output(localFile->getPath(), std::ios::binary | std::ios::trunc);
    output.write(fileContent.data(), static_cast<std::streamsize>(fileContent.size()));
    output.close();
    if (!output) {
        ERR("保存 Excel 临时文件失败: fileId={}", fdfsFileId);
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_TEMP_FILE_ERROR);
    }
    return localFile;
}

}  // namespace excelParserService
