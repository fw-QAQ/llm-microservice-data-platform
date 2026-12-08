#pragma once

#include <memory>

#include "fileService.pb.h"

namespace fileService {

class FileBusiness;

class FileServiceImpl : public chat2Data::fileService::FileService {
public:
    /**
     * @brief 创建文件 RPC 接口对象，将收到的文件操作请求交给文件业务层处理。
     * @throws chat2Data::Chat2DataException 业务对象为空时报 FILE_INVALID_ARGUMENT。
     */
    explicit FileServiceImpl(std::shared_ptr<FileBusiness> business);
    /** @brief 释放文件 RPC 接口对象持有的业务引用，由服务器在全部请求结束后销毁。 */
    ~FileServiceImpl() override;

    // 以下指针遵循 Proto 固定签名，只借用，不负责释放。
    // 每个方法回显 request_id，ClosureGuard 保证 done 最多完成一次；异常转换为协议错误。
    // 参数约束复用 FileBusiness，失败清空结果和响应附件，不输出内部异常正文。

    /**
     * @brief 保存待上传文件基本信息的 RPC 接口。
     * @note 用户选择文件后先登记文件名、大小和后缀，取得文件 ID，再使用该 ID 上传文件内容。
     */
    void UploadFileInfo(google::protobuf::RpcController* controller,
              const chat2Data::fileService::UploadFileInfoRequest* request,
              chat2Data::fileService::UploadFileInfoResponse* response,
              google::protobuf::Closure* done) override;

    /**
     * @brief 获取指定文件详情的 RPC 接口。
     * @note 根据文件 ID 返回当前用户的文件名、大小、上传时间和后缀，供页面展示文件信息。
     */
    void GetFileInfo(google::protobuf::RpcController* controller,
              const chat2Data::fileService::GetFileInfoRequest* request,
              chat2Data::fileService::GetFileInfoResponse* response,
              google::protobuf::Closure* done) override;

    /**
     * @brief 上传并解析 Excel 文件的 RPC 接口。
     * @note 用户在智能 Excel 页面上传 .xlsx 文件时，通过请求附件接收内容，保存原文件及工作表映射。
     *       TODO：通过数据库子服务创建各工作表对应的数据表并写入解析结果。
     */
    void UploadFile(google::protobuf::RpcController* controller,
              const chat2Data::fileService::UploadFileRequest* request,
              chat2Data::fileService::UploadFileResponse* response,
              google::protobuf::Closure* done) override;

    /**
     * @brief 下载用户原始文件的 RPC 接口。
     * @note 用户点击下载时，根据文件 ID 读取原文件，通过响应附件返回完整文件内容。
     */
    void DownloadFile(google::protobuf::RpcController* controller,
              const chat2Data::fileService::DownloadFileRequest* request,
              chat2Data::fileService::DownloadFileResponse* response,
              google::protobuf::Closure* done) override;

    /**
     * @brief 删除用户文件的 RPC 接口。
     * @note 用户删除文件时，清理原文件、文件信息和工作表映射，并删除相关缓存。
     *       TODO：通过数据库子服务清理各工作表对应的动态数据表。
     */
    void DeleteFile(google::protobuf::RpcController* controller,
              const chat2Data::fileService::DeleteFileRequest* request,
              chat2Data::fileService::DeleteFileResponse* response,
              google::protobuf::Closure* done) override;

    /**
     * @brief 分页预览 Excel 工作表数据的 RPC 接口。
     * @note 文件上传成功后，前端通过此接口请求工作表数据，用于智能 Excel 页面展示和翻页。
     *       TODO：接入数据库子服务；当前完成参数和文件检查后返回 FILE_DEPENDENCY_NOT_READY。
     */
    void PreviewExcel(google::protobuf::RpcController* controller,
              const chat2Data::fileService::PreviewExcelRequest* request,
              chat2Data::fileService::PreviewExcelResponse* response,
              google::protobuf::Closure* done) override;

    /**
     * @brief 获取当前用户文件列表的 RPC 接口。
     * @note 为页面提供已登记文件的名称、大小、上传时间及关联的聊天会话 ID。
     */
    void GetFileList(google::protobuf::RpcController* controller,
              const chat2Data::fileService::GetFileListRequest* request,
              chat2Data::fileService::GetFileListResponse* response,
              google::protobuf::Closure* done) override;

    /**
     * @brief 将对应文件与聊天会话关联的 RPC 接口。
     * @note 文件上传成功后建立关联，供用户点击聊天会话列表项时定位对应文件并跳转到智能 Excel 页面。
     *       TODO：接入 AI 子服务；当前完成文件和参数检查后返回 FILE_DEPENDENCY_NOT_READY，尚不保存关联。
     */
    void HandleFileChatSessionMap(google::protobuf::RpcController* controller,
              const chat2Data::fileService::HandleFileChatSessionMapRequest* request,
              chat2Data::fileService::HandleFileChatSessionMapResponse* response,
              google::protobuf::Closure* done) override;

    /**
     * @brief 上传 SQLite 数据库文件的 RPC 接口。
     * @note 用户在智能 DB 页面选择 .db 文件后，通过请求附件上传，返回文件 ID 供后续数据库连接使用。
     */
    void UploadSQLiteFile(google::protobuf::RpcController* controller,
              const chat2Data::fileService::UploadSQLiteFileRequest* request,
              chat2Data::fileService::UploadSQLiteFileResponse* response,
              google::protobuf::Closure* done) override;

    /**
     * @brief 获取 SQLite 原文件 FastDFS ID 的 RPC 接口。
     * @note 供数据库子服务连接 SQLite 前下载原文件使用，根据登录会话确认用户身份和文件归属。
     */
    void GetSQLiteFile(google::protobuf::RpcController* controller,
              const chat2Data::fileService::GetSQLiteFileRequest* request,
              chat2Data::fileService::GetSQLiteFileResponse* response,
              google::protobuf::Closure* done) override;

    /**
     * @brief 获取 Excel 各工作表对应数据库表名的 RPC 接口。
     * @note 供后续查询和处理 Excel 数据时定位对应的数据表；请求中的登录会话用于检查文件归属。
     *       TODO：接入数据库子服务创建动态表；当前返回已保存的预分配表名。
     */
    void GetWorksheetDBTables(google::protobuf::RpcController* controller,
              const chat2Data::fileService::GetWorksheetDBTablesRequest* request,
              chat2Data::fileService::GetWorksheetDBTablesResponse* response,
              google::protobuf::Closure* done) override;

private:
    std::shared_ptr<FileBusiness> _fileBusiness;  // 构建器创建的业务对象，覆盖全部 RPC 调用。
};

}  // namespace fileService
