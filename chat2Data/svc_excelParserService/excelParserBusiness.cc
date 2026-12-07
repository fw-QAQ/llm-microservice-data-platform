#include <cstdint>
#include <filesystem>
#include <system_error>
#include <utility>

#include <bite_scaffold/fdfs.h>
#include <bite_scaffold/log.h>

#include "errorHandler.h"
#include "excelParser.h"
#include "excelParserBusiness.h"
#include "utils.h"

namespace excelParserService {

ExcelParserBusiness::ExcelParserBusiness(const std::string& tempDirectory)
    : _excelParser(std::make_unique<ExcelParser>()), _tempDirectory(tempDirectory) {
    INF("{}", "Excel 解析业务初始化完成");
}

ExcelParserBusiness::~ExcelParserBusiness() = default;

std::vector<std::string> ExcelParserBusiness::getWorksheets(const std::string& fdfsFileId) const {
    //1.校验存储 ID，FastDFS 客户端由服务器构建器或直接调用业务的宿主提前初始化
    if (fdfsFileId.empty() || fdfsFileId.find('\0') != std::string::npos) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
    }

    //2.为本次下载准备 UUID 文件名；文件 ID 不参与路径拼接，并发调用不会按时间戳重名
    std::error_code error;
    const std::filesystem::path directory = _tempDirectory.empty()
        ? std::filesystem::temp_directory_path(error) / "chat2DataExcelParser"
        : std::filesystem::path(_tempDirectory);
    if (error) {
        ERR("准备 Excel 临时目录失败: fileId={}, reason={}", fdfsFileId, error.message());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_TEMP_FILE_ERROR);
    }
    std::filesystem::create_directories(directory, error);
    if (error) {
        ERR("创建 Excel 临时目录失败: directory={}, reason={}", directory.string(), error.message());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_TEMP_FILE_ERROR);
    }
    const std::filesystem::path tempFile = directory / ("excel_temp_" + chat2Data::Utils::uuid() + ".xlsx");
    try {
        //3.使用脚手架下载，再通过现有路径接口取得工作表列表
        if (!bitefdfs::FDFSClient::download_to_file(fdfsFileId, tempFile.string())) {
            ERR("下载 Excel 文件失败: fileId={}", fdfsFileId);
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_FILE_OPEN_ERROR);
        }
        auto worksheets = _excelParser->getWorksheetNames(tempFile.string());
        if (worksheets.empty()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_FILE_OPEN_ERROR);
        }

        //4.成功时显式删除；下载或解析抛异常时由下面的 catch 清理后原样重抛
        std::filesystem::remove(tempFile, error);
        if (error) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_TEMP_FILE_ERROR);
        }
        INF("读取工作表列表完成: fileId={}, count={}", fdfsFileId, worksheets.size());
        return worksheets;
    } catch (...) {
        std::filesystem::remove(tempFile, error);
        if (error) {
            ERR("清理 Excel 临时文件失败: path={}, reason={}", tempFile.string(), error.message());
        }
        throw;
    }
}

std::vector<chat2Data::excelParseService::WorksheetData> ExcelParserBusiness::parseExcel(
    const std::string& fdfsFileId, const std::vector<std::string>& worksheetNames) const {
    //1.ID 在业务入口校验；工作表名称及空列表解析全部的语义继续由解析器负责
    if (fdfsFileId.empty() || fdfsFileId.find('\0') != std::string::npos) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
    }

    //2.准备本次请求的独立临时文件，保留共享根目录，清理时只删除本次文件
    std::error_code error;
    const std::filesystem::path directory = _tempDirectory.empty()
        ? std::filesystem::temp_directory_path(error) / "chat2DataExcelParser"
        : std::filesystem::path(_tempDirectory);
    if (error) {
        ERR("准备 Excel 临时目录失败: fileId={}, reason={}", fdfsFileId, error.message());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_TEMP_FILE_ERROR);
    }
    std::filesystem::create_directories(directory, error);
    if (error) {
        ERR("创建 Excel 临时目录失败: directory={}, reason={}", directory.string(), error.message());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_TEMP_FILE_ERROR);
    }
    const std::filesystem::path tempFile = directory / ("excel_temp_" + chat2Data::Utils::uuid() + ".xlsx");
    try {
        //3.只下载一次、打开一次，批量读取工作表，任意一张失败则整次请求失败
        if (!bitefdfs::FDFSClient::download_to_file(fdfsFileId, tempFile.string())) {
            ERR("下载 Excel 文件失败: fileId={}", fdfsFileId);
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_FILE_OPEN_ERROR);
        }
        auto worksheets = _excelParser->getWorksheetData(tempFile.string(), worksheetNames);
        std::filesystem::remove(tempFile, error);
        if (error) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_TEMP_FILE_ERROR);
        }

        //4.逐个转换为协议数据，转换时移动原有字符串，避免再次复制整张工作表
        std::vector<chat2Data::excelParseService::WorksheetData> result;
        result.reserve(worksheets.size());
        for (auto& worksheet : worksheets) {
            result.push_back(convertToProtoWorksheetData(worksheet));
        }
        INF("解析 Excel 文件完成: fileId={}, count={}", fdfsFileId, result.size());
        return result;
    } catch (...) {
        std::filesystem::remove(tempFile, error);
        if (error) {
            ERR("清理 Excel 临时文件失败: path={}, reason={}", tempFile.string(), error.message());
        }
        throw;
    }
}

chat2Data::excelParseService::WorksheetData ExcelParserBusiness::convertToProtoWorksheetData(
    WorksheetData& worksheet) const {
    //1.设置名称和行列数，数据行数不包含表头
    chat2Data::excelParseService::WorksheetData protoData;
    protoData.set_name(std::move(worksheet._name));
    protoData.set_total_rows(static_cast<std::int32_t>(worksheet._rows.size()));
    protoData.set_total_cols(static_cast<std::int32_t>(worksheet._columns.size()));

    //2.逐列填写表头及推断类型
    for (auto& column : worksheet._columns) {
        auto& protoColumn = *protoData.add_columns();
        protoColumn.set_name(std::move(column._name));
        protoColumn.set_type(std::move(column._type));
    }

    //3.逐行填写单元格原值及原生类型
    for (auto& row : worksheet._rows) {
        auto& protoRow = *protoData.add_rows();
        for (auto& cell : row) {
            auto& protoCell = *protoRow.add_cells();
            protoCell.set_value(std::move(cell._value));
            protoCell.set_type(std::move(cell._type));
        }
    }
    return protoData;
}

}  // namespace excelParserService
