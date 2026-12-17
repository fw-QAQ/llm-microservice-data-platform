#include <atomic>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>

#include <bite_scaffold/rpc.h>
#include <brpc/controller.h>
#include <brpc/server.h>

#include "databaseFactory.h"
#include "dbBusiness.h"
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

/** @brief 上传和通用下载传递二进制附件，GetSQLiteFile 只返回 ID 和原始文件名。 */
TEST_F(RpcImplTest, SQLiteAttachmentRoundTripsBinaryAndInternalLookupReturnsId) {
    //1.通过上传附件保存含零字节的文件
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
    //2.通用下载保留原始字节，跨用户请求清空响应附件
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

    //3.查询下载信息时检查两个字段和空附件
    rpc::GetSQLiteFileRequest lookup;
    lookup.set_session_id("valid-session");
    lookup.set_file_id(uploaded.result().file_id());
    rpc::GetSQLiteFileResponse found;
    brpc::Controller lookupController;
    service.GetSQLiteFile(&lookupController, &lookup, &found, nullptr);
    EXPECT_TRUE(lookupController.response_attachment().empty());
    EXPECT_EQ(found.result().file_name(), "附件.db");
    ASSERT_EQ(found.error_code(), 0);
    EXPECT_EQ(found.result().fdfsfileid(), _fileData->getFileInfoById(lookup.file_id())->_fdfsFileId);
}

/** @brief 真实文件 RPC 和 FastDFS 联调，同一数据库连接两次应独立下载并分别清理。 */
TEST_F(RpcImplTest, SQLiteConnectionsDownloadAndCleanUpIndependently) {
    //1.在测试临时目录生成有效的 SQLite 数据库并上传，保留含多个点的原文件名
    startFastDfs();
    startDependencies();
    databaseService::SQLiteConfig source;
    source._filePath = _directory + "/销售.2026.db";
    {
        std::unique_ptr<databaseService::IDatabase> writer = databaseService::DatabaseFactory::getInstance()
            .createDatabase(databaseService::DBType::SQLITE, source);
        writer->connect();
        writer->executeUpdate("CREATE TABLE 商品(id INTEGER PRIMARY KEY);");
    }
    std::ifstream input(source._filePath, std::ios::binary);
    ASSERT_TRUE(input);
    const std::string content((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    const std::string id = _business->uploadSQLiteFile(_userId, "销售.2026.db", content);
    _fileIds.push_back(id);

    //2.由数据库服务通过真实文件 RPC 查询元数据，独立下载两次
    std::unique_ptr<FileServiceImpl> service = std::make_unique<FileServiceImpl>(_business);
    const std::shared_ptr<brpc::Server> server = biterpc::RpcServerFactory::create(0, service.release());
    ASSERT_TRUE(server);
    _channels->setWatch("FileService");
    _channels->addNode("FileService", "127.0.0.1:" + std::to_string(server->listen_address().port));
    const std::shared_ptr<databaseService::DBConnMgr> manager = std::make_shared<databaseService::DBConnMgr>();
    databaseService::DBBusiness database(manager, _channels, databaseService::MySQLConfig());
    chat2Data::DatabaseService::DatabaseConfig config;
    config.set_type(chat2Data::DatabaseService::DATABASE_TYPE_SQLITE);
    config.mutable_sqlite_config()->set_file_id(id);
    config.mutable_sqlite_config()->set_readonly(true);
    const std::string first = database.connectDatabase(_userId, config, "valid-session", "first");
    const std::string second = database.connectDatabase(_userId, config, "valid-session", "second");
    //3.默认目录以数据库服务源码为基准，每个文件名只追加一个 UUID 和 .db 后缀
    ASSERT_TRUE(manager->getConnection(first));
    ASSERT_TRUE(manager->getConnection(second));
    const std::filesystem::path firstPath = manager->getConnection(first)->_localPath;
    const std::filesystem::path secondPath = manager->getConnection(second)->_localPath;
    const std::filesystem::path root = std::filesystem::path(__FILE__).parent_path().parent_path()
        .parent_path().parent_path() / "svc_dbService/build/sqlite";
    const std::regex pattern(R"(销售\.2026_[0-9a-f]{4}_[0-9a-f]{8}_[0-9a-f]{4}\.db)");
    EXPECT_NE(firstPath, secondPath);
    for (const std::filesystem::path& path : {firstPath, secondPath}) {
        EXPECT_EQ(path.parent_path(), root);
        EXPECT_TRUE(std::regex_match(path.filename().string(), pattern));
        EXPECT_EQ(std::filesystem::file_size(path), content.size());
    }

    //4.断开一个连接后，另一个仍能读取原表；按业务文件 ID 清理剩余连接
    database.disconnectDatabase(first, _userId);
    EXPECT_FALSE(std::filesystem::exists(firstPath));
    EXPECT_TRUE(std::filesystem::exists(secondPath));
    EXPECT_EQ(database.listTables(second, _userId), std::vector<std::string>{"商品"});
    database.disconnectFile(_userId, id);
    EXPECT_FALSE(std::filesystem::exists(secondPath));
    EXPECT_TRUE(std::filesystem::is_directory(root));

    //5.下载成功但 SQLite 打开失败时，指定的下载目录内也不应留下半成品
    const std::string invalidId = _business->uploadSQLiteFile(_userId, "损坏.db", "invalid SQLite content");
    _fileIds.push_back(invalidId);
    config.mutable_sqlite_config()->set_file_id(invalidId);
    const std::string downloads = _directory + "/downloads";
    databaseService::DBBusiness isolated(std::make_shared<databaseService::DBConnMgr>(), _channels,
        databaseService::MySQLConfig(), downloads);
    expectError([&] { isolated.connectDatabase(_userId, config, "valid-session", "invalid"); },
                ErrorCode::DB_CONNECTION_ERROR);
    EXPECT_TRUE(std::filesystem::is_empty(downloads));
    server->Stop(0);
    server->Join();
}

/** @brief 上传真实工作簿后核对入库数据，再改动副表，验证文件预览仍分页读取原表。 */
TEST_F(RpcImplTest, ExcelAttachmentImportsTablesAndPreviewReturnsRows) {
    //1.用附件上传一张有数据的工作表和一张空表，数据库 RPC 使用本机的 SQLite 内存库
    startFastDfs();
    startDependencies();
    FileServiceImpl service(_business);
    const std::string content = makeWorkbook();
    const std::string id = _business->saveFileInfo(_userId, "附件.xlsx", content.size(), "xlsx");
    _fileIds.push_back(id);
    rpc::UploadFileRequest upload;
    upload.set_request_id("excel-upload");
    upload.set_user_id(_userId);
    upload.set_session_id("valid-session");
    upload.set_file_id(id);
    rpc::UploadFileResponse uploaded;
    brpc::Controller controller;
    controller.request_attachment().append(content);
    service.UploadFile(&controller, &upload, &uploaded, nullptr);
    ASSERT_EQ(uploaded.error_code(), 0);

    //2.用文件服务保存的映射定位第一张表，通过数据库 RPC 核对导入的中文内容
    rpc::GetWorksheetDBTablesRequest tables;
    tables.set_file_id(id);
    tables.set_session_id("valid-session");
    rpc::GetWorksheetDBTablesResponse tableNames;
    service.GetWorksheetDBTables(nullptr, &tables, &tableNames, nullptr);
    ASSERT_EQ(tableNames.error_code(), 0);
    ASSERT_EQ(tableNames.result().worksheet_dbtables_size(), 2);
    const std::shared_ptr<brpc::Channel> channel = _channels->getNode("DataBaseService");
    ASSERT_TRUE(channel);
    chat2Data::DatabaseService::DatabaseService_Stub stub(channel.get());
    chat2Data::DatabaseService::GetTableDataRequest page;
    page.set_session_id("valid-session");
    page.set_db_connect_id(databaseService::EXCEL_DEFAULT_CONN_ID);
    page.set_table_name(tableNames.result().worksheet_dbtables(0));
    chat2Data::DatabaseService::GetTableDataResponse data;
    brpc::Controller readController;
    readController.set_timeout_ms(30000);
    stub.GetTableData(&readController, &page, &data, nullptr);
    ASSERT_FALSE(readController.Failed()) << readController.ErrorText();
    ASSERT_EQ(data.error_code(), 0);
    const chat2Data::DatabaseService::TableData& original = data.result().table_schema().table_data();
    ASSERT_EQ(original.rows_size(), 1);
    ASSERT_EQ(original.rows(0).cells_size(), 3);
    EXPECT_EQ(original.rows(0).cells(2), "中文内容");

    //3.让数据库服务把删除操作应用到当前用户的副表，确认普通查询只剩零行
    chat2Data::DatabaseService::ExecuteSQLRequest change;
    change.set_session_id(page.session_id());
    change.set_db_connect_id(page.db_connect_id());
    change.set_sql("DELETE FROM `" + page.table_name() + "`;");
    chat2Data::DatabaseService::ExecuteSQLResponse changed;
    brpc::Controller writeController;
    writeController.set_timeout_ms(30000);
    writeController.set_max_retry(0);
    stub.ExecuteSQL(&writeController, &change, &changed, nullptr);
    ASSERT_FALSE(writeController.Failed()) << writeController.ErrorText();
    ASSERT_EQ(changed.error_code(), 0);
    ASSERT_EQ(changed.affected_rows(), 1);
    brpc::Controller copyController;
    copyController.set_timeout_ms(30000);
    stub.GetTableData(&copyController, &page, &data, nullptr);
    ASSERT_FALSE(copyController.Failed()) << copyController.ErrorText();
    ASSERT_EQ(data.error_code(), 0);
    ASSERT_TRUE(data.result().table_schema().has_table_data());
    ASSERT_EQ(data.result().table_schema().table_data().total_rows(), 0);

    //4.预览应恢复工作表原名，返回原始单元格和分页信息，同时保留空工作表
    rpc::PreviewExcelRequest preview;
    preview.set_session_id("valid-session");
    preview.set_page_size(1);
    preview.set_user_id(_userId);
    preview.set_file_id(id);
    rpc::PreviewExcelResponse previewed;
    service.PreviewExcel(nullptr, &preview, &previewed, nullptr);
    ASSERT_EQ(previewed.error_code(), 0);
    EXPECT_EQ(previewed.result().file_id(), id);
    ASSERT_EQ(previewed.result().excel_data().sheets_size(), 2);
    const rpc::Sheet& sheet = previewed.result().excel_data().sheets(0);
    EXPECT_EQ(sheet.name(), "原始 数据");
    EXPECT_EQ(sheet.total_rows(), 1);
    EXPECT_EQ(sheet.page_size(), 1);
    EXPECT_EQ(sheet.current_page(), 1);
    EXPECT_EQ(sheet.total_pages(), 1);
    ASSERT_EQ(sheet.columns_size(), 3);
    EXPECT_EQ(sheet.columns(2), "说明");
    ASSERT_EQ(sheet.data_size(), 1);
    ASSERT_EQ(sheet.data(0).cells_size(), 3);
    EXPECT_EQ(sheet.data(0).cells(2), "中文内容");
    EXPECT_EQ(previewed.result().excel_data().sheets(1).name(), "空表");
    EXPECT_EQ(previewed.result().excel_data().sheets(1).data_size(), 0);

    //5.请求超出数据范围的页时，原表总行数不变。会话失效时不能把上一次的结果返回给调用方
    preview.set_page_number(2);
    service.PreviewExcel(nullptr, &preview, &previewed, nullptr);
    ASSERT_EQ(previewed.error_code(), 0);
    ASSERT_EQ(previewed.result().excel_data().sheets_size(), 2);
    EXPECT_EQ(previewed.result().excel_data().sheets(0).total_rows(), 1);
    EXPECT_EQ(previewed.result().excel_data().sheets(0).data_size(), 0);
    preview.set_session_id("invalid-session");
    service.PreviewExcel(nullptr, &preview, &previewed, nullptr);
    EXPECT_EQ(previewed.error_code(), static_cast<int>(ErrorCode::DB_SESSION_INVALID));
    EXPECT_FALSE(previewed.has_result());

    //6.没有已提交的会话关联，文件服务应拒绝写入，最后删除本次上传的文件和工作表
    rpc::HandleFileChatSessionMapRequest map;
    map.set_user_id(_userId);
    map.set_file_id(id);
    map.set_chat_session_id("chat-session");
    rpc::HandleFileChatSessionMapResponse mapped;
    service.HandleFileChatSessionMap(nullptr, &map, &mapped, nullptr);
    EXPECT_EQ(mapped.error_code(), static_cast<int>(ErrorCode::FILE_INVALID_ARGUMENT));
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
