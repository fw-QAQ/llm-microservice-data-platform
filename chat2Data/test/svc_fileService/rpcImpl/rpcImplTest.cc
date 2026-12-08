#include <atomic>

#include <brpc/controller.h>

#include "fileServiceImpl.h"
#include "testSupport.h"

namespace fileService {
namespace test {
namespace {

class CountingClosure : public google::protobuf::Closure {
public:
    void Run() override { ++_count; }
    std::atomic<int> _count{0};  // 验证每次 RPC 在成功和异常路径均只回调一次。
};

}  // namespace

using RpcImplTest = DataTest;
using chat2Data::ErrorCode;
namespace rpc = chat2Data::fileService;

TEST_F(RpcImplTest, AllElevenMethodsEchoRequestIdClearFailuresAndCompleteOnce) {
    FileServiceImpl service(_business);
    const auto* descriptor = service.GetDescriptor();
    ASSERT_EQ(descriptor->method_count(), 11);
    CountingClosure done;
    for (int index = 0; index < descriptor->method_count(); ++index) {
        const auto* method = descriptor->method(index);
        std::unique_ptr<google::protobuf::Message> request(service.GetRequestPrototype(method).New());
        std::unique_ptr<google::protobuf::Message> response(service.GetResponsePrototype(method).New());
        request->GetReflection()->SetString(request.get(), request->GetDescriptor()->FindFieldByName("request_id"),
                                            "request-" + std::to_string(index));
        const auto* result = response->GetDescriptor()->FindFieldByName("result");
        if (result) {
            response->GetReflection()->MutableMessage(response.get(), result);
        }
        brpc::Controller controller;
        controller.response_attachment().append("stale-data");
        service.CallMethod(method, &controller, request.get(), response.get(), &done);
        const auto* reflection = response->GetReflection();
        EXPECT_EQ(reflection->GetString(*response, response->GetDescriptor()->FindFieldByName("request_id")),
                  "request-" + std::to_string(index));
        EXPECT_NE(reflection->GetInt32(*response, response->GetDescriptor()->FindFieldByName("error_code")), 0);
        if (result) {
            EXPECT_FALSE(reflection->HasField(*response, result));
        }
        EXPECT_TRUE(controller.response_attachment().empty());
        EXPECT_EQ(done._count.load(), index + 1);
    }
}

TEST_F(RpcImplTest, MetadataInfoAndListContainOnlyProtocolFields) {
    FileServiceImpl service(_business);
    rpc::UploadFileInfoRequest upload;
    upload.set_request_id("metadata");
    upload.set_user_id(_userId);
    upload.mutable_file_info()->set_filename("元数据.xlsx");
    upload.mutable_file_info()->set_file_size(20);
    upload.mutable_file_info()->set_file_ext("xlsx");
    rpc::UploadFileInfoResponse created;
    CountingClosure done;
    service.UploadFileInfo(nullptr, &upload, &created, &done);
    ASSERT_EQ(created.error_code(), 0);
    ASSERT_TRUE(created.has_result());
    _fileIds.push_back(created.result().file_id());

    rpc::GetFileInfoRequest get;
    get.set_request_id("get");
    get.set_user_id(_userId);
    get.set_file_id(created.result().file_id());
    rpc::GetFileInfoResponse info;
    service.GetFileInfo(nullptr, &get, &info, &done);
    ASSERT_EQ(info.error_code(), 0);
    EXPECT_EQ(info.result().file_name(), "元数据.xlsx");
    EXPECT_EQ(info.result().file_size(), 20);
    rpc::GetFileListRequest list;
    list.set_user_id(_userId);
    rpc::GetFileListResponse files;
    service.GetFileList(nullptr, &list, &files, &done);
    ASSERT_EQ(files.error_code(), 0);
    ASSERT_EQ(files.result().file_list_size(), 1);
    EXPECT_EQ(files.result().file_list(0).file_id(), created.result().file_id());
    EXPECT_EQ(done._count.load(), 3);
}

TEST_F(RpcImplTest, SQLiteAttachmentRoundTripsBinaryAndInternalLookupReturnsId) {
    startFastDfs();
    startDependencies();
    FileServiceImpl service(_business);
    const std::string content("binary\0sqlite\0data", 18);
    rpc::UploadSQLiteFileRequest upload;
    upload.set_request_id("sqlite-upload");
    upload.set_user_id(_userId);
    upload.set_filename("附件.db");
    rpc::UploadSQLiteFileResponse uploaded;
    brpc::Controller controller;
    controller.request_attachment().append(content);
    service.UploadSQLiteFile(&controller, &upload, &uploaded, nullptr);
    ASSERT_EQ(uploaded.error_code(), 0);
    _fileIds.push_back(uploaded.result().file_id());
    rpc::DownloadFileRequest download;
    download.set_request_id("download");
    download.set_user_id(_userId);
    download.set_file_id(uploaded.result().file_id());
    rpc::DownloadFileResponse downloaded;
    brpc::Controller downloadController;
    downloadController.response_attachment().append("stale");
    service.DownloadFile(&downloadController, &download, &downloaded, nullptr);
    ASSERT_EQ(downloaded.error_code(), 0);
    EXPECT_EQ(downloadController.response_attachment().to_string(), content);
    download.set_user_id("another-user");
    service.DownloadFile(&downloadController, &download, &downloaded, nullptr);
    EXPECT_EQ(downloaded.error_code(), static_cast<int>(ErrorCode::FILE_ACCESS_DENIED));
    EXPECT_TRUE(downloadController.response_attachment().empty());

    rpc::GetSQLiteFileRequest lookup;
    lookup.set_session_id("valid-session");
    lookup.set_file_id(uploaded.result().file_id());
    rpc::GetSQLiteFileResponse found;
    service.GetSQLiteFile(nullptr, &lookup, &found, nullptr);
    ASSERT_EQ(found.error_code(), 0);
    EXPECT_EQ(found.result().fdfsfileid(), _fileData->getFileInfoById(lookup.file_id())->_fdfsFileId);
}

TEST_F(RpcImplTest, ExcelAttachmentMapsTablesAndTodoEndpointsReturnExplicitErrors) {
    startFastDfs();
    startDependencies();
    FileServiceImpl service(_business);
    const std::string content = makeWorkbook();
    const auto id = _business->saveFileInfo(_userId, "附件.xlsx", content.size(), "xlsx");
    _fileIds.push_back(id);
    rpc::UploadFileRequest upload;
    upload.set_request_id("excel-upload");
    upload.set_user_id(_userId);
    upload.set_file_id(id);
    rpc::UploadFileResponse uploaded;
    brpc::Controller controller;
    controller.request_attachment().append(content);
    service.UploadFile(&controller, &upload, &uploaded, nullptr);
    ASSERT_EQ(uploaded.error_code(), 0);
    rpc::GetWorksheetDBTablesRequest tables;
    tables.set_file_id(id);
    tables.set_session_id("valid-session");
    rpc::GetWorksheetDBTablesResponse tableNames;
    service.GetWorksheetDBTables(nullptr, &tables, &tableNames, nullptr);
    ASSERT_EQ(tableNames.error_code(), 0);
    EXPECT_EQ(tableNames.result().worksheet_dbtables_size(), 2);

    rpc::PreviewExcelRequest preview;
    preview.set_user_id(_userId);
    preview.set_file_id(id);
    rpc::PreviewExcelResponse previewed;
    service.PreviewExcel(nullptr, &preview, &previewed, nullptr);
    EXPECT_EQ(previewed.error_code(), static_cast<int>(ErrorCode::FILE_DEPENDENCY_NOT_READY));
    EXPECT_FALSE(previewed.has_result());
    rpc::HandleFileChatSessionMapRequest map;
    map.set_user_id(_userId);
    map.set_file_id(id);
    map.set_chat_session_id("chat-session");
    rpc::HandleFileChatSessionMapResponse mapped;
    service.HandleFileChatSessionMap(nullptr, &map, &mapped, nullptr);
    EXPECT_EQ(mapped.error_code(), static_cast<int>(ErrorCode::FILE_DEPENDENCY_NOT_READY));
    rpc::DeleteFileRequest erase;
    erase.set_user_id(_userId);
    erase.set_file_id(id);
    rpc::DeleteFileResponse deleted;
    service.DeleteFile(nullptr, &erase, &deleted, nullptr);
    EXPECT_EQ(deleted.error_code(), 0);
}

TEST_F(RpcImplTest, UnknownExceptionCannotEscapeRpcBoundaryOrLeaveOldResults) {
    const auto file = makeFile();
    _fileData->updateFileCache(file);
    _redis->hset("file:" + file._fileId, "fileName", "[]");
    FileServiceImpl service(_business);
    rpc::GetFileInfoRequest request;
    request.set_request_id("unknown-error");
    request.set_user_id(_userId);
    request.set_file_id(file._fileId);
    rpc::GetFileInfoResponse response;
    response.mutable_result()->set_file_name("stale");
    CountingClosure done;
    EXPECT_NO_THROW(service.GetFileInfo(nullptr, &request, &response, &done));
    EXPECT_EQ(response.error_code(), static_cast<int>(ErrorCode::FILE_BUSINESS_ERROR));
    EXPECT_EQ(response.request_id(), "unknown-error");
    EXPECT_FALSE(response.has_result());
    EXPECT_EQ(done._count.load(), 1);
}

}  // namespace test
}  // namespace fileService
