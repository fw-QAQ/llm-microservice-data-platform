#include <algorithm>
#include <chrono>
#include <codecvt>
#include <locale>
#include <stdexcept>
#include <thread>
#include <utility>

#include <bite_scaffold/fdfs.h>
#include <bite_scaffold/log.h>
#include <bite_scaffold/rpc.h>
#include <brpc/controller.h>

#include "aiService.pb.h"
#include "errorHandler.h"
#include "dbService.pb.h"
#include "excelParseService.pb.h"
#include "fileBusiness.h"
#include "fileData.h"
#include "userService.pb.h"
#include "utils.h"
#include "worksheetData.h"

namespace fileService {
namespace {

void validateId(const std::string& value) {
    // ID 对应 VARCHAR(32)，只作为标识使用，不参与路径拼接。
    if (value.empty() || value.size() > 32 || value.find('\0') != std::string::npos) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
}

std::string validateFileName(const std::string& fileName) {
    //1.名称是单个路径片段，保留通过校验的原始内容，不做编码、截断或字符替换
    if (fileName.empty() || fileName == "." || fileName == ".."
        || fileName.find_first_of("/\\") != std::string::npos) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
    for (unsigned char character : fileName) {
        if (character < ' ' || character == 127) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
        }
    }
    try {
        // VARCHAR(64) 按字符而非 UTF-8 字节数限制；转换同时验证 UTF-8 编码。
        std::wstring_convert<std::codecvt_utf8<char32_t>, char32_t> converter;
        const std::u32string characters = converter.from_bytes(fileName);
        if (characters.size() > 64 || converter.converted() != fileName.size()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
        }
    } catch (const std::range_error&) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }

    //2.统一后缀的大小写，不改变原始文件名
    const std::size_t dot = fileName.find_last_of('.');
    if (dot == std::string::npos || dot == 0) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
    std::string extension = fileName.substr(dot);
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char character) {
        return character >= 'A' && character <= 'Z' ? character + ('a' - 'A') : character;
    });
    if (extension != ".xlsx" && extension != ".db") {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
    return extension;
}

}  // namespace

FileBusiness::FileBusiness(std::shared_ptr<FileData> fileData, std::shared_ptr<WorksheetData> worksheetData,
                           std::shared_ptr<biterpc::SvcChannels> serviceChannels,
                           const std::string& userServiceName, const std::string& excelServiceName,
                           std::size_t maxFileBytes, int rpcTimeoutMs, const std::string& dbServiceName)
    : _fileData(std::move(fileData)), _worksheetData(std::move(worksheetData)),
      _serviceChannels(std::move(serviceChannels)), _userServiceName(userServiceName),
      _excelServiceName(excelServiceName), _dbServiceName(dbServiceName),
      _maxFileBytes(maxFileBytes), _rpcTimeoutMs(rpcTimeoutMs) {
    if (!_fileData || !_worksheetData || !_serviceChannels || _userServiceName.empty()
        || _excelServiceName.empty() || _dbServiceName.empty() || _maxFileBytes == 0 || _rpcTimeoutMs <= 0) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
}

std::string FileBusiness::saveFileInfo(const std::string& userId, const std::string& fileName,
                                      std::int64_t fileSize, const std::string& fileExt) {
    //1.元数据入口校验一次；后缀兼容前端传入的不带点写法
    validateId(userId);
    const std::string extension = validateFileName(fileName);
    std::string requestedExt = fileExt;
    //检测是否带有控制字符
    if (!requestedExt.empty() && requestedExt.front() != '.') {
        requestedExt.insert(requestedExt.begin(), '.');
    }
    //把所有小写改大写
    std::transform(requestedExt.begin(), requestedExt.end(), requestedExt.begin(), [](unsigned char character) {
        return character >= 'A' && character <= 'Z' ? character + ('a' - 'A') : character;
    });
    if (requestedExt != extension || fileSize <= 0 || static_cast<std::uint64_t>(fileSize) > _maxFileBytes) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }

    //2.生成独立业务 ID 和秒级时间，先保存元数据，内容与聊天关联均为空
    FileInfo fileInfo;
    fileInfo._fileId = chat2Data::Utils::uuid();
    fileInfo._fileName = fileName;
    fileInfo._fileSize = fileSize;
    fileInfo._uploadTime = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    fileInfo._fileExt = extension;
    fileInfo._userId = userId;
    _fileData->saveFileInfo(fileInfo);

    //3.提交后失效缓存；失效失败明确报告已提交，而不伪装数据库回滚
    invalidateCaches(fileInfo._fileId);
    return fileInfo._fileId;
}

FileInfo FileBusiness::getFileInfo(const std::string& userId, const std::string& fileId) {
    return getOwnedFile(userId, fileId);
}

void FileBusiness::uploadFile(const std::string& userId, const std::string& requestedFileId,
                              const std::string& fileContent, const std::string& requestId,
                              const std::string& sessionId) {
    //1.元数据读取复用归属检查，附件大小必须等于先前声明值
    const FileInfo fileInfo = getOwnedFile(userId, requestedFileId);
    // 数据库可能按不区分大小写的排序规则查询，后续写入和失效统一使用记录中的真实业务 ID。
    const std::string& fileId = fileInfo._fileId;
    if (fileInfo._fileExt != ".xlsx" || fileContent.empty() || fileContent.size() > _maxFileBytes
        || static_cast<std::uint64_t>(fileInfo._fileSize) != fileContent.size()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
    if (!fileInfo._fdfsFileId.empty()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_ALREADY_UPLOADED);
    }

    //2.通过 SDK 上传原始二进制内容，并保存文件ID
    const std::optional<std::string> uploadedId = bitefdfs::FDFSClient::upload_from_buff(fileContent);
    if (!uploadedId || uploadedId->empty()) {
        ERR("上传Excel原文件失败: fileId={}, userId={}", fileId, userId);
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_FDFS_ERROR);
    }
    bool updateAttempted = false;
    bool mappingsCommitted = false;
    std::vector<WorksheetInfo> worksheets;
    std::vector<std::string> attemptedTables;
    try {
        //3.更新文件的 FastDFS ID，已经上传过的文件不能再次写入新内容
        if (uploadedId->size() > 64) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_FDFS_ERROR);
        }
        updateAttempted = true;
        if (!_fileData->updateFastDfsFileId(fileId, *uploadedId)) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_CONCURRENT_MODIFICATION);
        }
        invalidateCaches(fileId);

        //4.只传 FastDFS ID，由 Excel 服务下载及清理自己的解析临时文件
        std::shared_ptr<brpc::Channel> channel = _serviceChannels->getNode(_excelServiceName);
        if (!channel) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
        }
        chat2Data::excelParseService::ExcelParserService_Stub stub(channel.get());
        chat2Data::excelParseService::GetWorksheetsRequest namesRequest;
        namesRequest.set_request_id(requestId);
        namesRequest.set_fdfs_file_id(*uploadedId);
        chat2Data::excelParseService::GetWorksheetsResponse namesResponse;
        brpc::Controller namesController;
        namesController.set_timeout_ms(_rpcTimeoutMs);
        namesController.set_max_retry(0);
        stub.GetWorksheets(&namesController, &namesRequest, &namesResponse, nullptr);
        if (namesController.Failed()) {
            ERR("读取工作表RPC失败: fileId={}, reason={}", fileId, namesController.ErrorText());
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
        }
        if (namesResponse.error_code() != 0) {
            throw chat2Data::Chat2DataException(static_cast<chat2Data::ErrorCode>(namesResponse.error_code()));
        }
        if (namesResponse.worksheets().empty()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
        }

        //5.按工作簿顺序解析表头、列类型与数据，写操作不自动重试
        chat2Data::excelParseService::ParseExcelRequest parseRequest;
        parseRequest.set_request_id(requestId);
        parseRequest.set_fdfs_file_id(*uploadedId);
        for (const std::string& name : namesResponse.worksheets()) {
            parseRequest.add_worksheets(name);
        }
        chat2Data::excelParseService::ParseExcelResponse parseResponse;
        brpc::Controller parseController;
        parseController.set_timeout_ms(_rpcTimeoutMs);
        parseController.set_max_retry(0);
        stub.ParseExcel(&parseController, &parseRequest, &parseResponse, nullptr);
        if (parseController.Failed()) {
            ERR("解析Excel RPC失败: fileId={}, reason={}", fileId, parseController.ErrorText());
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
        }
        if (parseResponse.error_code() != 0) {
            throw chat2Data::Chat2DataException(static_cast<chat2Data::ErrorCode>(parseResponse.error_code()));
        }
        if (parseResponse.worksheets_size() != namesResponse.worksheets_size()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
        }

        //6.保留原 worksheet 名称，规范化数据库标识并追加 UUID，分配后的表名不超过 64 个字符
        for (int index = 0; index < parseResponse.worksheets_size(); ++index) {
            const chat2Data::excelParseService::WorksheetData& worksheet = parseResponse.worksheets(index);
            if (worksheet.name() != namesResponse.worksheets(index)) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
            }
            std::wstring_convert<std::codecvt_utf8<char32_t>, char32_t> converter;
            std::u32string tableCharacters;
            try {
                tableCharacters = converter.from_bytes(worksheet.name());
            } catch (const std::range_error&) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
            }
            if (tableCharacters.empty() || tableCharacters.size() > 32
                || converter.converted() != worksheet.name().size()) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
            }
            for (char32_t& character : tableCharacters) {
                if (!((character >= U'a' && character <= U'z') || (character >= U'A' && character <= U'Z')
                    || (character >= U'0' && character <= U'9') || character == U'_'
                    || (character >= 0x4E00 && character <= 0x9FFF))) {
                    character = U'_';
                }
            }
            std::string tableName = converter.to_bytes(tableCharacters);
            if (tableName.front() >= '0' && tableName.front() <= '9') {
                tableName = "sheet_" + tableName;
            }
            WorksheetInfo worksheetInfo;
            worksheetInfo._fileId = fileId;
            worksheetInfo._worksheetName = worksheet.name();
            worksheetInfo._dbTableName = tableName + "_" + chat2Data::Utils::uuid();
            worksheets.push_back(std::move(worksheetInfo));
        }

        //7.调用数据库服务创建动态表并写入数据，全部完成后才提交工作表映射
        const std::shared_ptr<brpc::Channel> dbChannel = _serviceChannels->getNode(_dbServiceName);
        if (!dbChannel) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
        }
        chat2Data::DatabaseService::DatabaseService_Stub dbStub(dbChannel.get());
        for (int index = 0; index < parseResponse.worksheets_size(); ++index) {
            chat2Data::DatabaseService::ImportExcelDataRequest importRequest;
            importRequest.set_request_id(requestId);
            importRequest.set_session_id(sessionId);
            importRequest.set_db_connect_id("excel_default");
            importRequest.set_table_name(worksheets[index]._dbTableName);
            *importRequest.mutable_worksheet_data() = parseResponse.worksheets(index);
            chat2Data::DatabaseService::ImportExcelDataResponse importResponse;
            brpc::Controller importController;
            importController.set_timeout_ms(_rpcTimeoutMs);
            importController.set_max_retry(0);
            // 收到的工作表已经解压，发给数据库服务时需重新压缩，避免同一张大表在第二次传输时超限。
            importController.set_request_compress_type(brpc::COMPRESS_TYPE_SNAPPY);
            attemptedTables.push_back(worksheets[index]._dbTableName);
            dbStub.ImportExcelData(&importController, &importRequest, &importResponse, nullptr);
            if (importController.Failed()) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
            }
            if (importResponse.error_code() != 0) {
                throw chat2Data::Chat2DataException(static_cast<chat2Data::ErrorCode>(importResponse.error_code()));
            }
            if (importResponse.result().table_name() != worksheets[index]._dbTableName
                || importResponse.result().imported_rows() != parseResponse.worksheets(index).rows_size()) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
            }
        }
        _worksheetData->saveWorksheets(fileId, worksheets);
        mappingsCommitted = true;
        invalidateCaches(fileId);
        INF("Excel原文件及映射保存完成: fileId={}, worksheets={}", fileId, worksheets.size());
    } catch (...) {
        //8.映射已经提交时保留完整上传，仅报告缓存失败；其他失败反向补偿本次对象
        if (!mappingsCommitted && !attemptedTables.empty()) {
            try {
                const std::shared_ptr<brpc::Channel> channel = _serviceChannels->getNode(_dbServiceName);
                if (!channel) {
                    throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
                }
                chat2Data::DatabaseService::DropTableExcelRequest cleanupRequest;
                cleanupRequest.set_request_id(requestId);
                cleanupRequest.set_session_id(sessionId);
                cleanupRequest.set_db_connect_id("excel_default");
                for (const std::string& table : attemptedTables) {
                    cleanupRequest.add_table_names(table);
                }
                chat2Data::DatabaseService::DropTableExcelResponse cleanupResponse;
                brpc::Controller cleanupController;
                cleanupController.set_timeout_ms(_rpcTimeoutMs);
                cleanupController.set_max_retry(0);
                chat2Data::DatabaseService::DatabaseService_Stub stub(channel.get());
                stub.DropTableExcel(&cleanupController, &cleanupRequest, &cleanupResponse, nullptr);
                if (cleanupController.Failed() || cleanupResponse.error_code() != 0
                    || cleanupResponse.result().failed_tables_size() != 0) {
                    throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
                }
            } catch (const std::exception& error) {
                // 保留文件和映射，使用户再次删除时仍可定位待清理表，不把未知提交结果当成已回滚。
                _worksheetData->saveWorksheets(fileId, worksheets);
                mappingsCommitted = true;
                ERR("上传补偿未完成，保留映射供删除重试: fileId={}, reason={}", fileId, error.what());
            }
        }
        if (!mappingsCommitted) {
            bool removeUploadedFile = !updateAttempted;
            try {
                if (updateAttempted) {
                    const std::optional<FileInfo> current = _fileData->getFileInfoById(fileId);
                    if (current && current->_fdfsFileId == *uploadedId) {
                        removeUploadedFile = _fileData->updateFastDfsFileId(fileId, "");
                    } else {
                        removeUploadedFile = true;
                    }
                    invalidateCaches(fileId);
                }
            } catch (const std::exception& error) {
                ERR("上传补偿未全部完成: fileId={}, fdfsId={}, reason={}", fileId, *uploadedId, error.what());
            }
            if (removeUploadedFile && !bitefdfs::FDFSClient::remove(*uploadedId)) {
                ERR("上传失败后清理远端文件失败: fileId={}, fdfsId={}", fileId, *uploadedId);
            }
        }
        throw;
    }
}

std::string FileBusiness::downloadFile(const std::string& userId, const std::string& fileId) {
    //1.读取元数据并核对归属，元数据阶段不能下载
    const FileInfo fileInfo = getOwnedFile(userId, fileId);
    if (fileInfo._fdfsFileId.empty()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_CONTENT_NOT_UPLOADED);
    }

    //2.从 FastDFS 下载原文件并核对文件大小
    std::string fileContent;
    if (!bitefdfs::FDFSClient::download_to_buff(fileInfo._fdfsFileId, fileContent)
        || fileContent.size() != static_cast<std::uint64_t>(fileInfo._fileSize)) {
        ERR("下载原文件失败或大小不符: fileId={}, fdfsId={}", fileInfo._fileId, fileInfo._fdfsFileId);
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_FDFS_ERROR);
    }
    return fileContent;
}

void FileBusiness::deleteFile(const std::string& userId, const std::string& requestedFileId,
    const std::string& requestId, const std::string& sessionId) {
    constexpr int CACHE_DELETE_DELAY_MILLISECONDS = 500;

    //1.先确认归属，清理数据库资源后删除原文件；失败保留元数据供重试
    const FileInfo fileInfo = getOwnedFile(userId, requestedFileId);
    const std::string& fileId = fileInfo._fileId;
    // 文件清理前逐个调用 AI 服务。没有关联时不依赖 AI 服务，失败时保留文件供用户重试。
    const std::vector<std::string> sessions = _fileData->getChatSessionIdsByFileId(fileId);
    for (const std::string& id : sessions) {
        std::shared_ptr<brpc::Channel> channel = _serviceChannels->getNode("AiService");
        if (!channel) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_DEPENDENCY_NOT_READY);
        }
        chat2Data::AiService::AIService_Stub stub(channel.get());
        chat2Data::AiService::DeleteSessionRequest request;
        request.set_request_id(requestId);
        request.set_user_id(userId);
        request.set_chat_session_id(id);
        chat2Data::AiService::DeleteSessionResponse response;
        brpc::Controller controller;
        controller.set_timeout_ms(_rpcTimeoutMs);
        controller.set_max_retry(0);
        stub.DeleteSession(&controller, &request, &response, nullptr);
        // 并发删除同一个会话时，另一请求已删除的记录无需再次删除。
        if (controller.Failed() || (response.error_code() != 0
            && response.error_code() != static_cast<int>(chat2Data::ErrorCode::AI_SESSION_NOT_FOUND))) {
            ERR("删除文件关联会话失败: fileId={}, chatSessionId={}, code={}", fileId, id, response.error_code());
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
        }
    }

    // 数据库清理在原文件和映射删除前完成；失败保留完整定位信息，允许安全重试。
    const std::vector<WorksheetInfo> worksheets = _worksheetData->getWorksheetsByFileId(fileId);
    if (!fileInfo._fdfsFileId.empty() || !worksheets.empty()) {
        const std::shared_ptr<brpc::Channel> channel = _serviceChannels->getNode(_dbServiceName);
        if (!channel) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
        }
        chat2Data::DatabaseService::DatabaseService_Stub stub(channel.get());
        brpc::Controller controller;
        controller.set_timeout_ms(_rpcTimeoutMs);
        controller.set_max_retry(0);
        if (fileInfo._fileExt == ".db") {
            chat2Data::DatabaseService::DisconnectDatabaseRequest request;
            request.set_request_id(requestId);
            request.set_session_id(sessionId);
            request.set_file_id(fileId);
            request.set_user_id(userId);
            chat2Data::DatabaseService::DisconnectDatabaseResponse response;
            stub.DisconnectDatabase(&controller, &request, &response, nullptr);
            if (controller.Failed() || response.error_code() != 0) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
            }
        } else if (!worksheets.empty()) {
            chat2Data::DatabaseService::DropTableExcelRequest request;
            request.set_request_id(requestId);
            request.set_session_id(sessionId);
            request.set_db_connect_id("excel_default");
            for (const WorksheetInfo& worksheet : worksheets) {
                request.add_table_names(worksheet._dbTableName);
            }
            chat2Data::DatabaseService::DropTableExcelResponse response;
            stub.DropTableExcel(&controller, &request, &response, nullptr);
            if (controller.Failed() || response.error_code() != 0 || response.result().failed_tables_size() != 0) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
            }
        }
    }
    if (!fileInfo._fdfsFileId.empty() && !bitefdfs::FDFSClient::remove(fileInfo._fdfsFileId)) {
        ERR("删除FastDFS原文件失败: fileId={}, fdfsId={}", fileId, fileInfo._fdfsFileId);
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_FDFS_ERROR);
    }

    //2.先删除文件和工作表映射缓存，删除失败时保留数据库记录并报告异常
    invalidateCaches(fileId);

    //3.数据库动态表已清理，再删除元数据并通过外键级联清理映射。
    // 元数据删除通过外键级联清理映射；重新比较 ID，避免删除并发上传的另一份内容。
    if (!_fileData->deleteFileInfoById(fileId, fileInfo._fdfsFileId)) {
        if (_fileData->getFileInfoById(fileId)) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_CONCURRENT_MODIFICATION);
        }
    }

    //4.等待 500 毫秒后再次删除两类缓存，清理并发查询读取旧记录后回填的缓存
    // sleep_for 的参数单位为毫秒，等待结束前当前删除请求不会返回成功。
    std::this_thread::sleep_for(std::chrono::milliseconds(CACHE_DELETE_DELAY_MILLISECONDS));
    invalidateCaches(fileId);
    INF("文件删除完成: fileId={}, userId={}", fileId, userId);
}

std::vector<FileInfo> FileBusiness::getFileList(const std::string& userId) {
    validateId(userId);
    return _fileData->getFileListByUserId(userId);
}

chat2Data::fileService::PreviewExcelResult FileBusiness::previewExcel(const std::string& userId,
    const std::string& fileId, int pageNumber, int pageSize, const std::string& requestId,
    const std::string& sessionId) {
    //1.仅本业务入口检查分页约定，Proto 未指定的数值 0 使用默认值
    const FileInfo fileInfo = getOwnedFile(userId, fileId);
    pageNumber = pageNumber == 0 ? 1 : pageNumber;
    pageSize = pageSize == 0 ? 50 : pageSize;
    static constexpr int MAX_PAGE_SIZE = 1000;
    if (fileInfo._fileExt != ".xlsx" || pageNumber < 1 || pageSize < 1 || pageSize > MAX_PAGE_SIZE) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
    if (fileInfo._fdfsFileId.empty()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_CONTENT_NOT_UPLOADED);
    }

    //2.复用已校验文件的工作表映射，逐表请求原始数据和分页信息
    const std::vector<WorksheetInfo> worksheets = _worksheetData->getWorksheetsByFileId(fileInfo._fileId);
    const std::shared_ptr<brpc::Channel> channel = _serviceChannels->getNode(_dbServiceName);
    if (!channel) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
    }
    chat2Data::fileService::PreviewExcelResult result;
    result.set_file_id(fileInfo._fileId);
    result.set_file_name(fileInfo._fileName);
    result.set_file_size(fileInfo._fileSize);
    result.set_file_ext(fileInfo._fileExt);
    chat2Data::DatabaseService::DatabaseService_Stub stub(channel.get());
    for (const WorksheetInfo& worksheet : worksheets) {
        chat2Data::DatabaseService::GetTableDataRequest request;
        request.set_request_id(requestId);
        request.set_session_id(sessionId);
        request.set_db_connect_id("excel_default");
        request.set_table_name(worksheet._dbTableName);
        request.set_force_original(true);
        request.set_page_number(pageNumber);
        request.set_page_size(pageSize);
        chat2Data::DatabaseService::GetTableDataResponse response;
        brpc::Controller controller;
        controller.set_timeout_ms(_rpcTimeoutMs);
        controller.set_max_retry(0);
        stub.GetTableData(&controller, &request, &response, nullptr);
        if (controller.Failed()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
        }
        if (response.error_code() != 0) {
            throw chat2Data::Chat2DataException(static_cast<chat2Data::ErrorCode>(response.error_code()));
        }
        if (!response.has_result() || !response.result().has_table_schema()
            || !response.result().table_schema().has_table_data()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
        }
        const chat2Data::DatabaseService::TableSchemaInfo& schema = response.result().table_schema();
        const chat2Data::DatabaseService::TableData& data = schema.table_data();
        chat2Data::fileService::Sheet& sheet = *result.mutable_excel_data()->add_sheets();
        sheet.set_name(worksheet._worksheetName);
        sheet.set_col_count(schema.column_info_size());
        sheet.set_total_rows(data.total_rows());
        sheet.set_current_page(data.current_page());
        sheet.set_total_pages(data.total_pages());
        sheet.set_page_size(data.page_size());
        for (const chat2Data::DatabaseService::ColumnInfo& column : schema.column_info()) {
            sheet.add_columns(column.name());
        }
        for (const chat2Data::DatabaseService::Row& row : data.rows()) {
            chat2Data::fileService::Row& output = *sheet.add_data();
            for (const std::string& cell : row.cells()) {
                output.add_cells(cell);
            }
        }
    }
    return result;
}

void FileBusiness::handleFileChatSessionMap(const std::string& userId, const std::string& fileId,
                                            const std::string& chatSessionId, const std::string& requestId) {
    //1.网关已调用 AI 服务。文件和会话的实际归属在文件行锁内一起检查，不使用旧缓存判断。
    validateId(userId);
    validateId(fileId);
    validateId(chatSessionId);
    if (!_fileData->updateChatSessionId(fileId, chatSessionId, userId)) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_NOT_FOUND);
    }

    //2.只清理文件详情，工作表内容没有变化。删除失败时向网关报告，允许重试相同请求。
    _fileData->deleteFileCache(fileId);
    INF("处理 Excel 会话入口完成: requestId={}, fileId={}, chatSessionId={}", requestId, fileId, chatSessionId);
}

std::string FileBusiness::uploadSQLiteFile(const std::string& userId, const std::string& fileName,
                                          const std::string& fileContent) {
    //1.SQLite 协议没有预先生成的 fileId，当前入口按附件实际字节数生成完整元数据
    validateId(userId);
    const std::string extension = validateFileName(fileName);
    if (extension != ".db" || fileContent.empty() || fileContent.size() > _maxFileBytes) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
    const std::optional<std::string> uploadedId = bitefdfs::FDFSClient::upload_from_buff(fileContent);
    if (!uploadedId || uploadedId->empty()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_FDFS_ERROR);
    }

    //2.保存数据库记录；事务提交结果不明确时先查询，再决定是否可以清理远端对象
    FileInfo fileInfo;
    fileInfo._fileId = chat2Data::Utils::uuid();
    fileInfo._fileName = fileName;
    fileInfo._fileSize = static_cast<std::int64_t>(fileContent.size());
    fileInfo._uploadTime = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    fileInfo._fileExt = extension;
    fileInfo._fdfsFileId = *uploadedId;
    fileInfo._userId = userId;
    try {
        if (uploadedId->size() > 64) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_FDFS_ERROR);
        }
        _fileData->saveFileInfo(fileInfo);
    } catch (...) {
        try {
            const std::optional<FileInfo> current = _fileData->getFileInfoById(fileInfo._fileId);
            if ((!current || current->_fdfsFileId != *uploadedId) && !bitefdfs::FDFSClient::remove(*uploadedId)) {
                ERR("SQLite上传补偿删除失败: fileId={}, fdfsId={}", fileInfo._fileId, *uploadedId);
            }
        } catch (const std::exception& error) {
            ERR("SQLite上传补偿未完成: fileId={}, fdfsId={}, reason={}",
                fileInfo._fileId, *uploadedId, error.what());
        }
        throw;
    }

    //3.不解析、不创建聊天关联，提交后的缓存故障单独报告
    invalidateCaches(fileInfo._fileId);
    INF("SQLite文件上传完成: fileId={}, userId={}", fileInfo._fileId, userId);
    return fileInfo._fileId;
}

FileInfo FileBusiness::getSQLiteFile(const std::string& sessionId, const std::string& fileId,
                                     const std::string& requestId) {
    //1.协议没有 userId，先通过登录会话获得身份，再复用文件归属检查
    const std::string userId = resolveUserId(sessionId, requestId);
    const FileInfo fileInfo = getOwnedFile(userId, fileId);
    if (fileInfo._fileExt != ".db") {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
    if (fileInfo._fdfsFileId.empty()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_CONTENT_NOT_UPLOADED);
    }

    //2.直接返回已核对的文件记录，数据库服务凭 FastDFS ID 下载原文件
    return fileInfo;
}

std::vector<std::string> FileBusiness::getWorksheetDBTables(const std::string& sessionId,
                                                          const std::string& requestedFileId,
                                                          const std::string& requestId) {
    //1.校验登录身份及文件归属，尚未上传的文件不能提供表名
    const std::string userId = resolveUserId(sessionId, requestId);
    const FileInfo fileInfo = getOwnedFile(userId, requestedFileId);
    const std::string& fileId = fileInfo._fileId;
    if (fileInfo._fileExt != ".xlsx") {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
    if (fileInfo._fdfsFileId.empty()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_CONTENT_NOT_UPLOADED);
    }

    //2.先读映射缓存，未命中查数据库并回填，空集合也可以缓存
    std::optional<std::vector<WorksheetInfo>> worksheets = _worksheetData->getWorksheetsFromCache(fileId);
    if (!worksheets) {
        worksheets = _worksheetData->getWorksheetsByFileId(fileId);
        _worksheetData->updateWorksheetCache(fileId, *worksheets);
    }
    std::vector<std::string> tableNames;
    for (const WorksheetInfo& worksheet : *worksheets) {
        tableNames.push_back(worksheet._dbTableName);
    }
    return tableNames;
}

FileInfo FileBusiness::getOwnedFile(const std::string& userId, const std::string& fileId) {
    //1.多个业务入口共享的参数和归属检查仅执行一次
    validateId(userId);
    validateId(fileId);
    std::optional<FileInfo> fileInfo = _fileData->getFileInfoFromCache(fileId);

    //2.Cache-Aside：缓存未命中才查询 MySQL，查询到后回填，不缓存不存在的文件
    if (!fileInfo) {
        fileInfo = _fileData->getFileInfoById(fileId);
        if (fileInfo) {
            _fileData->updateFileCache(*fileInfo);
        }
    }
    if (!fileInfo) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_NOT_FOUND);
    }
    if (fileInfo->_userId != userId) {
        WRN("拒绝跨用户文件访问: fileId={}, userId={}", fileId, userId);
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_ACCESS_DENIED);
    }
    return *fileInfo;
}

std::string FileBusiness::resolveUserId(const std::string& sessionId, const std::string& requestId) {
    //1.内部 RPC 复用用户服务的登录校验，不查询或复制用户数据库
    validateId(sessionId);
    std::shared_ptr<brpc::Channel> channel = _serviceChannels->getNode(_userServiceName);
    if (!channel) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
    }
    chat2Data::userService::UserService_Stub stub(channel.get());
    chat2Data::userService::IsSessionValidRequest request;
    request.set_request_id(requestId);
    request.set_session_id(sessionId);
    chat2Data::userService::IsSessionValidResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(_rpcTimeoutMs);
    controller.set_max_retry(0);
    stub.IsSessionValid(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
    }
    if (response.error_code() != 0) {
        throw chat2Data::Chat2DataException(static_cast<chat2Data::ErrorCode>(response.error_code()));
    }

    //2.无效会话不是空用户；成功响应缺少归属属于后端返回错误
    if (!response.is_valid()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_SESSION_INVALID);
    }
    if (response.user_id().empty()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_RPC_ERROR);
    }
    return response.user_id();
}

void FileBusiness::invalidateCaches(const std::string& fileId) {
    //1.文件缓存和映射缓存分别尝试删除，不能因第一个失败就放弃第二个
    bool failed = false;
    try {
        _fileData->deleteFileCache(fileId);
    } catch (const std::exception& error) {
        failed = true;
        ERR("文件缓存失效失败: fileId={}, reason={}", fileId, error.what());
    }
    try {
        _worksheetData->deleteWorksheetCache(fileId);
    } catch (const std::exception& error) {
        failed = true;
        ERR("worksheet缓存失效失败: fileId={}, reason={}", fileId, error.what());
    }

    //2.任一缓存删除失败都报告异常，由调用方按当前业务阶段处理
    if (failed) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_CACHE_INVALIDATION_ERROR);
    }
}

}  // namespace fileService
