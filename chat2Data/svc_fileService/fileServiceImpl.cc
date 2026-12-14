#include <utility>

#include <bite_scaffold/log.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>

#include "errorHandler.h"
#include "fileBusiness.h"
#include "fileServiceImpl.h"

namespace fileService {
namespace {

template <typename Response>
void setError(Response* response, google::protobuf::RpcController* controller, chat2Data::ErrorCode code) {
    const std::string requestId = response->request_id();
    response->Clear();
    response->set_request_id(requestId);
    response->set_error_code(static_cast<int>(code));
    response->set_error_msg(chat2Data::error2String(code));
    auto* brpcController = dynamic_cast<brpc::Controller*>(controller);
    if (brpcController) {
        brpcController->response_attachment().clear();
    }
    WRN("文件RPC失败: method={}, requestId={}, code={}", Response::descriptor()->name(), requestId,
        static_cast<int>(code));
}

}  // namespace

FileServiceImpl::FileServiceImpl(std::shared_ptr<FileBusiness> business) : _fileBusiness(std::move(business)) {
    if (!_fileBusiness) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
}

FileServiceImpl::~FileServiceImpl() = default;

void FileServiceImpl::UploadFileInfo(google::protobuf::RpcController* controller,
                             const chat2Data::fileService::UploadFileInfoRequest* request,
                             chat2Data::fileService::UploadFileInfoResponse* response,
                             google::protobuf::Closure* done) {
    //1.管理回调并初始化响应，框架保证请求和响应对象非空
    brpc::ClosureGuard doneGuard(done);
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.协议转换与业务调用，参数规则只由业务入口负责
        const auto& info = request->file_info();
        const auto fileId = _fileBusiness->saveFileInfo(
            request->user_id(), info.filename(), info.file_size(), info.file_ext());
        response->mutable_result()->set_file_id(fileId);

        //3.只有业务正常结束才返回成功
        response->set_error_code(static_cast<int>(chat2Data::ErrorCode::SUCCESS));
        INF("文件RPC完成: method=UploadFileInfo, requestId={}", request->request_id());
    } catch (const chat2Data::Chat2DataException& error) {
        setError(response, controller, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("文件RPC未知异常: method=UploadFileInfo, reason={}", error.what());
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    } catch (...) {
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    }
}

void FileServiceImpl::GetFileInfo(google::protobuf::RpcController* controller,
                             const chat2Data::fileService::GetFileInfoRequest* request,
                             chat2Data::fileService::GetFileInfoResponse* response,
                             google::protobuf::Closure* done) {
    //1.管理回调并初始化响应，框架保证请求和响应对象非空
    brpc::ClosureGuard doneGuard(done);
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.协议转换与业务调用，参数规则只由业务入口负责
        const FileInfo fileInfo = _fileBusiness->getFileInfo(request->user_id(), request->file_id());
        //构建rpc响应
        auto* result = response->mutable_result();
        result->set_file_id(fileInfo._fileId);
        result->set_file_name(fileInfo._fileName);
        result->set_file_size(fileInfo._fileSize);
        result->set_upload_time(fileInfo._uploadTime);
        result->set_file_ext(fileInfo._fileExt);

        //3.只有业务正常结束才返回成功
        response->set_error_code(static_cast<int>(chat2Data::ErrorCode::SUCCESS));
        INF("文件RPC完成: method=GetFileInfo, requestId={}", request->request_id());
    } catch (const chat2Data::Chat2DataException& error) {
        setError(response, controller, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("文件RPC未知异常: method=GetFileInfo, reason={}", error.what());
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    } catch (...) {
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    }
}

void FileServiceImpl::UploadFile(google::protobuf::RpcController* controller,
                             const chat2Data::fileService::UploadFileRequest* request,
                             chat2Data::fileService::UploadFileResponse* response,
                             google::protobuf::Closure* done) {
    //1.管理回调并初始化响应，框架保证请求和响应对象非空
    brpc::ClosureGuard doneGuard(done);
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.协议转换与业务调用，参数规则只由业务入口负责
        auto* brpcController = dynamic_cast<brpc::Controller*>(controller);
        if (!brpcController) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
        }
        //获取文件数据
        const std::string content = brpcController->request_attachment().to_string();
        _fileBusiness->uploadFile(request->user_id(), request->file_id(), content, request->request_id(), request->session_id());

        //3.只有业务正常结束才返回成功
        response->set_error_code(static_cast<int>(chat2Data::ErrorCode::SUCCESS));
        INF("文件RPC完成: method=UploadFile, requestId={}", request->request_id());
    } catch (const chat2Data::Chat2DataException& error) {
        setError(response, controller, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("文件RPC未知异常: method=UploadFile, reason={}", error.what());
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    } catch (...) {
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    }
}

void FileServiceImpl::DownloadFile(google::protobuf::RpcController* controller,
                             const chat2Data::fileService::DownloadFileRequest* request,
                             chat2Data::fileService::DownloadFileResponse* response,
                             google::protobuf::Closure* done) {
    //1.管理回调并初始化响应，框架保证请求和响应对象非空
    brpc::ClosureGuard doneGuard(done);
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.协议转换与业务调用，参数规则只由业务入口负责
        auto* brpcController = dynamic_cast<brpc::Controller*>(controller);
        if (!brpcController) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
        }
        brpcController->response_attachment().clear();
        const std::string content = _fileBusiness->downloadFile(request->user_id(), request->file_id());
        brpcController->response_attachment().append(content);

        //3.只有业务正常结束才返回成功
        response->set_error_code(static_cast<int>(chat2Data::ErrorCode::SUCCESS));
        INF("文件RPC完成: method=DownloadFile, requestId={}", request->request_id());
    } catch (const chat2Data::Chat2DataException& error) {
        setError(response, controller, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("文件RPC未知异常: method=DownloadFile, reason={}", error.what());
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    } catch (...) {
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    }
}

void FileServiceImpl::DeleteFile(google::protobuf::RpcController* controller,
                             const chat2Data::fileService::DeleteFileRequest* request,
                             chat2Data::fileService::DeleteFileResponse* response,
                             google::protobuf::Closure* done) {
    //1.管理回调并初始化响应，框架保证请求和响应对象非空
    brpc::ClosureGuard doneGuard(done);
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.协议转换与业务调用，参数规则只由业务入口负责
        _fileBusiness->deleteFile(request->user_id(), request->file_id(), request->request_id(), request->session_id());

        //3.只有业务正常结束才返回成功
        response->set_error_code(static_cast<int>(chat2Data::ErrorCode::SUCCESS));
        INF("文件RPC完成: method=DeleteFile, requestId={}", request->request_id());
    } catch (const chat2Data::Chat2DataException& error) {
        setError(response, controller, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("文件RPC未知异常: method=DeleteFile, reason={}", error.what());
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    } catch (...) {
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    }
}

void FileServiceImpl::PreviewExcel(google::protobuf::RpcController* controller,
                             const chat2Data::fileService::PreviewExcelRequest* request,
                             chat2Data::fileService::PreviewExcelResponse* response,
                             google::protobuf::Closure* done) {
    //1.管理回调并初始化响应，框架保证请求和响应对象非空
    brpc::ClosureGuard doneGuard(done);
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.协议转换与业务调用，参数规则只由业务入口负责
        *response->mutable_result() = _fileBusiness->previewExcel(request->user_id(), request->file_id(),
            request->page_number(), request->page_size(), request->request_id(), request->session_id());

        //3.只有业务正常结束才返回成功
        response->set_error_code(static_cast<int>(chat2Data::ErrorCode::SUCCESS));
        INF("文件RPC完成: method=PreviewExcel, requestId={}", request->request_id());
    } catch (const chat2Data::Chat2DataException& error) {
        setError(response, controller, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("文件RPC未知异常: method=PreviewExcel, reason={}", error.what());
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    } catch (...) {
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    }
}

void FileServiceImpl::GetFileList(google::protobuf::RpcController* controller,
                             const chat2Data::fileService::GetFileListRequest* request,
                             chat2Data::fileService::GetFileListResponse* response,
                             google::protobuf::Closure* done) {
    //1.管理回调并初始化响应，框架保证请求和响应对象非空
    brpc::ClosureGuard doneGuard(done);
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.协议转换与业务调用，参数规则只由业务入口负责
        const auto files = _fileBusiness->getFileList(request->user_id());
        auto* result = response->mutable_result();
        for (const auto& file : files) {
            auto* item = result->add_file_list();
            item->set_file_id(file._fileId);
            item->set_file_name(file._fileName);
            item->set_file_size(file._fileSize);
            item->set_upload_time(file._uploadTime);
            item->set_chat_session_id(file._chatSessionId);
        }

        //3.只有业务正常结束才返回成功
        response->set_error_code(static_cast<int>(chat2Data::ErrorCode::SUCCESS));
        INF("文件RPC完成: method=GetFileList, requestId={}", request->request_id());
    } catch (const chat2Data::Chat2DataException& error) {
        setError(response, controller, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("文件RPC未知异常: method=GetFileList, reason={}", error.what());
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    } catch (...) {
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    }
}

void FileServiceImpl::HandleFileChatSessionMap(google::protobuf::RpcController* controller,
                             const chat2Data::fileService::HandleFileChatSessionMapRequest* request,
                             chat2Data::fileService::HandleFileChatSessionMapResponse* response,
                             google::protobuf::Closure* done) {
    //1.管理回调并初始化响应，框架保证请求和响应对象非空
    brpc::ClosureGuard doneGuard(done);
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.协议转换与业务调用，参数规则只由业务入口负责
        // TODO：AI 子服务校验并建立聊天映射后，业务正常返回才设置成功码。
        _fileBusiness->handleFileChatSessionMap(
            request->user_id(), request->file_id(), request->chat_session_id());

        //3.只有业务正常结束才返回成功
        response->set_error_code(static_cast<int>(chat2Data::ErrorCode::SUCCESS));
        INF("文件RPC完成: method=HandleFileChatSessionMap, requestId={}", request->request_id());
    } catch (const chat2Data::Chat2DataException& error) {
        setError(response, controller, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("文件RPC未知异常: method=HandleFileChatSessionMap, reason={}", error.what());
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    } catch (...) {
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    }
}

void FileServiceImpl::UploadSQLiteFile(google::protobuf::RpcController* controller,
                             const chat2Data::fileService::UploadSQLiteFileRequest* request,
                             chat2Data::fileService::UploadSQLiteFileResponse* response,
                             google::protobuf::Closure* done) {
    //1.管理回调并初始化响应，框架保证请求和响应对象非空
    brpc::ClosureGuard doneGuard(done);
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.协议转换与业务调用，参数规则只由业务入口负责
        auto* brpcController = dynamic_cast<brpc::Controller*>(controller);
        if (!brpcController) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
        }
        const std::string content = brpcController->request_attachment().to_string();
        const auto fileId = _fileBusiness->uploadSQLiteFile(request->user_id(), request->filename(), content);
        response->mutable_result()->set_file_id(fileId);

        //3.只有业务正常结束才返回成功
        response->set_error_code(static_cast<int>(chat2Data::ErrorCode::SUCCESS));
        INF("文件RPC完成: method=UploadSQLiteFile, requestId={}", request->request_id());
    } catch (const chat2Data::Chat2DataException& error) {
        setError(response, controller, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("文件RPC未知异常: method=UploadSQLiteFile, reason={}", error.what());
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    } catch (...) {
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    }
}

void FileServiceImpl::GetSQLiteFile(google::protobuf::RpcController* controller,
                             const chat2Data::fileService::GetSQLiteFileRequest* request,
                             chat2Data::fileService::GetSQLiteFileResponse* response,
                             google::protobuf::Closure* done) {
    //1.管理回调并初始化响应，框架保证请求和响应对象非空
    brpc::ClosureGuard doneGuard(done);
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.只返回数据库服务下载和命名所需的两个字段
        const FileInfo fileInfo = _fileBusiness->getSQLiteFile(request->session_id(), request->file_id(),
            request->request_id());
        response->mutable_result()->set_fdfsfileid(fileInfo._fdfsFileId);
        response->mutable_result()->set_file_name(fileInfo._fileName);

        //3.只有业务正常结束才返回成功
        response->set_error_code(static_cast<int>(chat2Data::ErrorCode::SUCCESS));
        INF("文件RPC完成: method=GetSQLiteFile, requestId={}", request->request_id());
    } catch (const chat2Data::Chat2DataException& error) {
        setError(response, controller, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("文件RPC未知异常: method=GetSQLiteFile, reason={}", error.what());
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    } catch (...) {
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    }
}

void FileServiceImpl::GetWorksheetDBTables(google::protobuf::RpcController* controller,
                             const chat2Data::fileService::GetWorksheetDBTablesRequest* request,
                             chat2Data::fileService::GetWorksheetDBTablesResponse* response,
                             google::protobuf::Closure* done) {
    //1.管理回调并初始化响应，框架保证请求和响应对象非空
    brpc::ClosureGuard doneGuard(done);
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.协议转换与业务调用，参数规则只由业务入口负责
        const auto tables = _fileBusiness->getWorksheetDBTables(
            request->session_id(), request->file_id(), request->request_id());
        auto* result = response->mutable_result();
        for (const auto& table : tables) {
            result->add_worksheet_dbtables(table);
        }

        //3.只有业务正常结束才返回成功
        response->set_error_code(static_cast<int>(chat2Data::ErrorCode::SUCCESS));
        INF("文件RPC完成: method=GetWorksheetDBTables, requestId={}", request->request_id());
    } catch (const chat2Data::Chat2DataException& error) {
        setError(response, controller, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("文件RPC未知异常: method=GetWorksheetDBTables, reason={}", error.what());
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    } catch (...) {
        setError(response, controller, chat2Data::ErrorCode::FILE_BUSINESS_ERROR);
    }
}

}  // namespace fileService
