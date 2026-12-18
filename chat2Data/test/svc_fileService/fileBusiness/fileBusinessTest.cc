#include <algorithm>
#include <chrono>
#include <fstream>
#include <future>
#include <iterator>
#include <mutex>
#include <thread>

#include <OpenXLSX/OpenXLSX.hpp>
#include <bite_scaffold/fdfs.h>
#include <bite_scaffold/rpc.h>
#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gflags/gflags.h>

#include "chatSessionData.h"
#include "chatSessionMgr.h"
#include "utils.h"
#include "excelParseService.pb.h"
#include "testSupport.h"

namespace fileService {
namespace test {
namespace {

class RejectingExcelService : public chat2Data::excelParseService::ExcelParserService {
public:
    void GetWorksheets(google::protobuf::RpcController*,
                       const chat2Data::excelParseService::GetWorksheetsRequest* request,
                       chat2Data::excelParseService::GetWorksheetsResponse* response,
                       google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        std::lock_guard<std::mutex> lock(_mutex);
        _fileId = request->fdfs_file_id();
        response->set_error_code(static_cast<int>(chat2Data::ErrorCode::EXCEL_PARSE_ERROR));
    }

    std::string getFileId() {
        std::lock_guard<std::mutex> lock(_mutex);
        return _fileId;
    }

private:
    std::mutex _mutex;  // 同步 RPC 写入与测试线程读取。
    std::string _fileId;  // 被拒绝请求的 FastDFS ID，用于检查补偿确实删除了本次对象。
};

}  // namespace

using FileBusinessTest = DataTest;
using chat2Data::ErrorCode;

TEST_F(FileBusinessTest, MetadataPreservesOriginalNameAndNormalizesExtension) {
    const std::string id = _business->saveFileInfo(_userId, "中文 文件.XLSX", 15, "XLSX");
    _fileIds.push_back(id);
    EXPECT_LE(id.size(), 32U);
    EXPECT_FALSE(_fileData->getFileInfoFromCache(id));
    const auto info = _business->getFileInfo(_userId, id);
    EXPECT_EQ(info._fileName, "中文 文件.XLSX");
    EXPECT_EQ(info._fileExt, ".xlsx");
    EXPECT_EQ(info._fileSize, 15);
    EXPECT_GT(info._uploadTime, 0);
    EXPECT_TRUE(info._fdfsFileId.empty());
    EXPECT_TRUE(info._chatSessionId.empty());
    EXPECT_TRUE(_fileData->getFileInfoFromCache(id));
}

TEST_F(FileBusinessTest, ValidatesFileNameAsSinglePathComponentAndCountsUtf8Characters) {
    for (const auto& name : {"../file.xlsx", "dir/file.xlsx", "dir\\file.xlsx", ".", "..", "file.xls", ""}) {
        expectError([&] { _business->saveFileInfo(_userId, name, 1, "xlsx"); }, ErrorCode::FILE_INVALID_ARGUMENT);
    }
    expectError([&] { _business->saveFileInfo(_userId, "file.xlsx", 0, "xlsx"); }, ErrorCode::FILE_INVALID_ARGUMENT);
    expectError([&] { _business->saveFileInfo(_userId, "file.xlsx", -1, "xlsx"); }, ErrorCode::FILE_INVALID_ARGUMENT);
    expectError([&] { _business->saveFileInfo(_userId, "file.xlsx", 1, "db"); }, ErrorCode::FILE_INVALID_ARGUMENT);
    expectError([&] { _business->saveFileInfo(_userId, "file.xlsx", 11 * 1024 * 1024, "xlsx"); },
                ErrorCode::FILE_INVALID_ARGUMENT);
    expectError([&] { _business->saveFileInfo(_userId, std::string(60, 'a') + ".xlsx", 1, "xlsx"); },
                ErrorCode::FILE_INVALID_ARGUMENT);
    std::string chineseName;
    for (int index = 0; index < 59; ++index) {
        chineseName += "中";
    }
    const auto id = _business->saveFileInfo(_userId, chineseName + ".xlsx", 1, "xlsx");
    _fileIds.push_back(id);
    EXPECT_EQ(_business->getFileInfo(_userId, id)._fileName, chineseName + ".xlsx");
    expectError([&] { _business->saveFileInfo(_userId, "bad\nname.xlsx", 1, "xlsx"); },
                ErrorCode::FILE_INVALID_ARGUMENT);
    expectError([&] { _business->saveFileInfo(_userId, std::string("bad\0name.xlsx", 13), 1, "xlsx"); },
                ErrorCode::FILE_INVALID_ARGUMENT);
}

TEST_F(FileBusinessTest, OwnershipMissingFileAndMetadataOnlyAreDistinctErrors) {
    const auto file = makeFile();
    expectError([&] { _business->getFileInfo("other-user", file._fileId); }, ErrorCode::FILE_ACCESS_DENIED);
    expectError([&] { _business->downloadFile(_userId, file._fileId); }, ErrorCode::FILE_CONTENT_NOT_UPLOADED);
    expectError([&] { _business->getFileInfo(_userId, "missing-file"); }, ErrorCode::FILE_NOT_FOUND);
    expectError([&] { _business->getFileInfo("", file._fileId); }, ErrorCode::FILE_INVALID_ARGUMENT);
    expectError([&] { _business->deleteFile("other-user", file._fileId); }, ErrorCode::FILE_ACCESS_DENIED);
    EXPECT_TRUE(_fileData->getFileInfoById(file._fileId));
    _business->deleteFile(_userId, file._fileId);
    EXPECT_FALSE(_fileData->getFileInfoById(file._fileId));
    EXPECT_FALSE(_fileData->getFileInfoFromCache(file._fileId));
}

TEST_F(FileBusinessTest, CacheInvalidationUsesStoredIdWhenDatabaseLookupIgnoresCase) {
    auto file = makeFile();
    ASSERT_TRUE(_fileData->deleteFileInfoById(file._fileId, ""));
    file._fileId = "case_" + file._fileId;
    _fileIds.push_back(file._fileId);
    _fileData->saveFileInfo(file);
    _business->getFileInfo(_userId, file._fileId);
    ASSERT_TRUE(_fileData->getFileInfoFromCache(file._fileId));
    std::string requestedId = file._fileId;
    std::transform(requestedId.begin(), requestedId.end(), requestedId.begin(), [](unsigned char character) {
        return character >= 'a' && character <= 'z' ? character - ('a' - 'A') : character;
    });
    _business->deleteFile(_userId, requestedId);
    EXPECT_FALSE(_fileData->getFileInfoById(file._fileId));
    EXPECT_FALSE(_fileData->getFileInfoFromCache(file._fileId));
}

TEST_F(FileBusinessTest, DeleteStopsBeforeDatabaseWhenFirstCacheInvalidationFails) {
    const auto file = makeFile();
    _fileData->updateFileCache(file);

    //1.文件缓存可正常删除，工作表缓存使用不可用的 Redis，检查首次清理失败时的处理顺序
    auto redisConfig = _redisConfig;
    redisConfig.host = "127.0.0.1";
    redisConfig.port = 1;
    auto redis = biteredis::RedisFactory::create(redisConfig);
    auto worksheets = std::make_shared<WorksheetData>(_database, redis);
    FileBusiness business(_fileData, worksheets, _channels);

    //2.首次清理缓存失败必须保留数据库记录，已经清理的文件缓存保持未命中
    expectError([&] { business.deleteFile(_userId, file._fileId); }, ErrorCode::FILE_CACHE_INVALIDATION_ERROR);
    EXPECT_TRUE(_fileData->getFileInfoById(file._fileId));
    EXPECT_FALSE(_fileData->getFileInfoFromCache(file._fileId));
}

TEST_F(FileBusinessTest, DelayedDeleteRemovesCachesRefilledAfterDatabaseDeletion) {
    //1.保存文件和工作表映射，并预先填入两类缓存
    const auto file = makeFile();
    WorksheetInfo worksheet;
    worksheet._fileId = file._fileId;
    worksheet._worksheetName = "销售明细";
    worksheet._dbTableName = "sales_" + file._fileId;
    const std::vector<WorksheetInfo> worksheets = {worksheet};
    _worksheetData->saveWorksheets(file._fileId, worksheets);
    _fileData->updateFileCache(file);
    _worksheetData->updateWorksheetCache(file._fileId, worksheets);

    //2.等待删除线程完成数据库删除，此时请求应仍在等待第二次缓存清理
    auto deletion = std::async(std::launch::async, [&] { _business->deleteFile(_userId, file._fileId); });
    bool databaseDeleted = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        if (!_fileData->getFileInfoById(file._fileId)) {
            databaseDeleted = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_TRUE(databaseDeleted);
    const bool deletionPending = deletion.wait_for(std::chrono::milliseconds(0)) == std::future_status::timeout;
    EXPECT_TRUE(deletionPending);

    //3.模拟较早读到旧记录的请求，在数据库删除后才将旧文件信息和映射回填到 Redis
    if (databaseDeleted && deletionPending) {
        _fileData->updateFileCache(file);
        _worksheetData->updateWorksheetCache(file._fileId, worksheets);
    }

    //4.第二次清理必须移除这两类旧缓存，数据库中的映射也应随文件记录删除
    EXPECT_NO_THROW(deletion.get());
    EXPECT_FALSE(_fileData->getFileInfoFromCache(file._fileId));
    EXPECT_FALSE(_worksheetData->getWorksheetsFromCache(file._fileId));
    EXPECT_TRUE(_worksheetData->getWorksheetsByFileId(file._fileId).empty());
}

// 按创建顺序的反向绑定两个会话。丢失一次文件更新后重试，入口仍指向最后绑定的会话。
TEST_F(FileBusinessTest, ExcelBindingRetryKeepsLatestShortcutAndSeparateCaches) {
    //1.准备两个会话，文件只登记元数据时不能建立关联。
    const FileInfo file = makeFile();
    const std::string& fileId = file._fileId;
    std::shared_ptr<aiService::ChatSessionData> data =
        std::make_shared<aiService::ChatSessionData>(_database, _redis);
    aiService::ChatSessionMgr sessions(data, _fileData);
    aiService::ChatSessionInfo older;
    older._chatSessionId = chat2Data::Utils::uuid();
    older._userId = _userId;
    older._sessionType = "excel";
    older._model = "test";
    sessions.saveChatSession(older);
    aiService::ChatSessionInfo newer = older;
    newer._chatSessionId = chat2Data::Utils::uuid();
    sessions.saveChatSession(newer);
    expectError([&] { sessions.updateSessionFile(newer, fileId); }, ErrorCode::AI_FILE_MISMATCH);
    expectError([&] { _business->handleFileChatSessionMap(_userId, fileId, newer._chatSessionId); },
                ErrorCode::FILE_CONTENT_NOT_UPLOADED);

    //2.模拟已上传的文件，预热两类缓存。只提交主关联时，文件详情及缓存都不应改变。
    ASSERT_TRUE(_fileData->updateFastDfsFileId(fileId, "uploaded"));
    _business->getFileInfo(_userId, fileId);
    ASSERT_TRUE(sessions.getChatSessionById(newer._chatSessionId));
    ASSERT_TRUE(data->getChatSessionFromCache(newer._chatSessionId));
    sessions.updateSessionFile(newer, fileId);
    EXPECT_FALSE(data->getChatSessionFromCache(newer._chatSessionId));
    EXPECT_EQ(data->getChatSessionById(newer._chatSessionId)->_fileId, fileId);
    EXPECT_TRUE(_fileData->getFileInfoById(fileId)->_chatSessionId.empty());
    EXPECT_TRUE(_fileData->getFileInfoFromCache(fileId).has_value());

    //3.模拟第一次未送达文件服务，重试整个绑定后文件入口可用，只有文件缓存被清理。
    sessions.updateSessionFile(newer, fileId);
    ASSERT_TRUE(sessions.getChatSessionById(newer._chatSessionId));
    _business->handleFileChatSessionMap(_userId, fileId, newer._chatSessionId);
    EXPECT_FALSE(_fileData->getFileInfoFromCache(fileId));
    EXPECT_TRUE(data->getChatSessionFromCache(newer._chatSessionId).has_value());
    EXPECT_EQ(_business->getFileInfo(_userId, fileId)._chatSessionId, newer._chatSessionId);
    expectError([&] { _business->handleFileChatSessionMap("other", fileId, older._chatSessionId); },
                ErrorCode::FILE_ACCESS_DENIED);
    expectError([&] { _business->handleFileChatSessionMap(_userId, fileId, older._chatSessionId); },
                ErrorCode::FILE_INVALID_ARGUMENT);

    //4.较早创建的会话最后完成绑定。两次提交以及旧请求迟到都不能改变这个顺序。
    sessions.updateSessionFile(older, fileId);
    // 新绑定提交后，旧请求先到达文件服务，也不能阻塞随后到达的新入口。
    _business->handleFileChatSessionMap(_userId, fileId, newer._chatSessionId);
    _business->handleFileChatSessionMap(_userId, fileId, older._chatSessionId);
    _business->handleFileChatSessionMap(_userId, fileId, older._chatSessionId);
    sessions.updateSessionFile(newer, fileId);
    _business->handleFileChatSessionMap(_userId, fileId, newer._chatSessionId);
    EXPECT_EQ(_business->getFileInfo(_userId, fileId)._chatSessionId, older._chatSessionId);
    EXPECT_EQ(_fileData->getChatSessionIdsByFileId(fileId).size(), 2U);

    //5.尝试把已绑定的会话换到另一份文件，两边都应拒绝。
    const FileInfo another = makeFile();
    ASSERT_TRUE(_fileData->updateFastDfsFileId(another._fileId, "another-upload"));
    expectError([&] { sessions.updateSessionFile(older, another._fileId); }, ErrorCode::AI_FILE_MISMATCH);
    expectError([&] { _business->handleFileChatSessionMap(_userId, another._fileId, older._chatSessionId); },
                ErrorCode::FILE_INVALID_ARGUMENT);
    EXPECT_TRUE(_fileData->getFileInfoById(another._fileId)->_chatSessionId.empty());

    //6.删除较早绑定的会话保留入口，删除入口指向的会话后清空它。
    newer._fileId = fileId;
    older._fileId = fileId;
    sessions.deleteChatSession(newer);
    EXPECT_EQ(_fileData->getFileInfoById(fileId)->_chatSessionId, older._chatSessionId);
    sessions.deleteChatSession(older);
    EXPECT_TRUE(_fileData->getFileInfoById(fileId)->_chatSessionId.empty());
}

// 使用较小的 brpc 上限复现大响应。解析返回和数据库导入任一段漏掉压缩，上传都会失败。
TEST_F(FileBusinessTest, CompressesWorksheetAcrossBothRpcCalls) {
    //1.生成重复内容，单元格正文共 64 KiB，避免为测试分配数十 MiB 的数据。
    const std::string path = _directory + "/repeated.xlsx";
    const std::string value(256, 'x');
    OpenXLSX::XLDocument document;
    document.create(path, OpenXLSX::XLDoNotOverwrite);
    OpenXLSX::XLWorksheet sheet = document.workbook().worksheet("Sheet1");
    sheet.cell("A1").value() = "说明";
    for (std::uint32_t row = 2; row <= 257; ++row) {
        sheet.cell(row, 1).value() = value;
    }
    document.save();
    document.close();
    std::ifstream input(path, std::ios::binary);
    ASSERT_TRUE(input);
    const std::string content(std::istreambuf_iterator<char>(input), {});

    //2.只在本用例把消息上限降到 16 KiB，退出时由 FlagSaver 恢复原配置。
    gflags::FlagSaver restore;
    ASSERT_FALSE(gflags::SetCommandLineOption("max_body_size", "16384").empty());
    startFastDfs();
    startDependencies();
    const std::string id = _business->saveFileInfo(_userId, "repeated.xlsx", content.size(), "xlsx");
    _fileIds.push_back(id);
    _business->uploadFile(_userId, id, content, "upload-compressed");

    //3.从数据库读取最后一行，核对两次传输后行数和正文完整。
    const chat2Data::fileService::PreviewExcelResult preview = _business->previewExcel(_userId, id, 256, 1);
    ASSERT_EQ(preview.excel_data().sheets_size(), 1);
    const chat2Data::fileService::Sheet& result = preview.excel_data().sheets(0);
    EXPECT_EQ(result.total_rows(), 256);
    ASSERT_EQ(result.data_size(), 1);
    ASSERT_EQ(result.data(0).cells_size(), 2);
    EXPECT_EQ(result.data(0).cells(1), value);
}

TEST_F(FileBusinessTest, RealExcelUploadParsesByIdSavesMappingsAndDownloadsExactBinary) {
    startFastDfs();
    startDependencies();
    const std::string content = makeWorkbook();
    const auto id = _business->saveFileInfo(_userId, "原始数据.xlsx", content.size(), "xlsx");
    _fileIds.push_back(id);
    _business->uploadFile(_userId, id, content, "upload-real-excel");
    const auto info = _business->getFileInfo(_userId, id);
    ASSERT_FALSE(info._fdfsFileId.empty());
    EXPECT_EQ(_business->downloadFile(_userId, id), content);
    const auto mappings = _worksheetData->getWorksheetsByFileId(id);
    ASSERT_EQ(mappings.size(), 2U);
    EXPECT_EQ(mappings.front()._worksheetName, "原始 数据");
    EXPECT_EQ(mappings.front()._dbTableName.find("原始_数据_"), 0U);
    expectError([&] { _business->uploadFile(_userId, id, content, "repeat"); }, ErrorCode::FILE_ALREADY_UPLOADED);
    EXPECT_EQ(_fileData->getFileInfoById(id)->_fdfsFileId, info._fdfsFileId);

    const auto tables = _business->getWorksheetDBTables("valid-session", id, "tables");
    ASSERT_EQ(tables.size(), mappings.size());
    EXPECT_EQ(tables.front(), mappings.front()._dbTableName);
    EXPECT_TRUE(_worksheetData->getWorksheetsFromCache(id));
    expectError([&] { _business->getWorksheetDBTables("other-session", id, "denied"); },
                ErrorCode::FILE_ACCESS_DENIED);
    expectError([&] { _business->getWorksheetDBTables("invalid-session", id, "invalid"); },
                ErrorCode::FILE_SESSION_INVALID);
    const chat2Data::fileService::PreviewExcelResult preview = _business->previewExcel(_userId, id, 0, 0);
    EXPECT_EQ(preview.file_id(), id);
    EXPECT_EQ(preview.excel_data().sheets_size(), 2);
    expectError([&] { _business->previewExcel(_userId, id, -1, 50); }, ErrorCode::FILE_INVALID_ARGUMENT);
    expectError([&] { _business->handleFileChatSessionMap(_userId, id, "chat-id"); },
                ErrorCode::FILE_INVALID_ARGUMENT);
    EXPECT_TRUE(_fileData->getFileInfoById(id)->_chatSessionId.empty());

    _business->deleteFile(_userId, id);
    EXPECT_TRUE(_worksheetData->getWorksheetsByFileId(id).empty());
    EXPECT_FALSE(_worksheetData->getWorksheetsFromCache(id));
    EXPECT_FALSE(_fileData->getFileInfoFromCache(id));
    EXPECT_TRUE(bitefdfs::FDFSClient::remove(info._fdfsFileId));
}

/** @brief SQLite 上传后查询原名和 FastDFS ID，拒绝其他用户访问。 */
TEST_F(FileBusinessTest, SQLiteUploadBuildsMetadataAndInternalLookupReturnsFastDfsId) {
    //1.上传含零字节的 SQLite 测试内容并核对保存的元数据
    startFastDfs();
    startDependencies();
    const std::string content("SQLite format 3\0binary\0content", 30);
    const auto id = _business->uploadSQLiteFile(_userId, "数据库.db", content);
    _fileIds.push_back(id);
    const auto info = _business->getFileInfo(_userId, id);
    EXPECT_EQ(info._fileSize, content.size());
    EXPECT_EQ(info._fileExt, ".db");
    EXPECT_TRUE(info._chatSessionId.empty());
    EXPECT_EQ(_business->downloadFile(_userId, id), content);
    //2.同一条元数据提供下载 ID 和原始文件名
    const FileInfo lookup = _business->getSQLiteFile("valid-session", id, "sqlite-lookup");
    EXPECT_EQ(lookup._fdfsFileId, info._fdfsFileId);
    EXPECT_EQ(lookup._fileName, info._fileName);
    EXPECT_TRUE(_worksheetData->getWorksheetsByFileId(id).empty());
    expectError([&] { _business->getSQLiteFile("other-session", id, "denied"); }, ErrorCode::FILE_ACCESS_DENIED);
    expectError([&] { _business->uploadSQLiteFile(_userId, "wrong.xlsx", content); },
                ErrorCode::FILE_INVALID_ARGUMENT);
}

TEST_F(FileBusinessTest, FailedParserRpcResetsClaimAndRemovesOnlyNewRemoteObject) {
    startFastDfs();
    auto service = std::make_unique<RejectingExcelService>();
    auto* borrowed = service.get();
    auto server = biterpc::RpcServerFactory::create(0, service.release());
    ASSERT_TRUE(server);
    _channels->addNode("ExcelParserService", "127.0.0.1:" + std::to_string(server->listen_address().port));
    const auto id = _business->saveFileInfo(_userId, "失败.xlsx", 10, "xlsx");
    _fileIds.push_back(id);
    expectError([&] { _business->uploadFile(_userId, id, std::string(10, 'x'), "reject"); },
                ErrorCode::EXCEL_PARSE_ERROR);
    EXPECT_TRUE(_fileData->getFileInfoById(id)->_fdfsFileId.empty());
    EXPECT_FALSE(_fileData->getFileInfoFromCache(id));
    EXPECT_TRUE(_worksheetData->getWorksheetsByFileId(id).empty());
    const std::string uploadedId = borrowed->getFileId();
    ASSERT_FALSE(uploadedId.empty());
    std::string content;
    EXPECT_FALSE(bitefdfs::FDFSClient::download_to_buff(uploadedId, content));
    EXPECT_TRUE(bitefdfs::FDFSClient::remove(uploadedId));
    server->Stop(0);
    server->Join();
}

TEST_F(FileBusinessTest, MissingParserNodeCompensatesAndAttachmentSizeMismatchDoesNotUpload) {
    startFastDfs();
    const auto file = makeFile();
    expectError([&] { _business->uploadFile(_userId, file._fileId, "short", "size"); },
                ErrorCode::FILE_INVALID_ARGUMENT);
    expectError([&] { _business->uploadFile(_userId, file._fileId, std::string(10, 'x'), "no-node"); },
                ErrorCode::FILE_RPC_ERROR);
    EXPECT_TRUE(_fileData->getFileInfoById(file._fileId)->_fdfsFileId.empty());
}

TEST_F(FileBusinessTest, CacheInvalidationFailureReportsCommittedMetadata) {
    auto redisConfig = _redisConfig;
    redisConfig.host = "127.0.0.1";
    redisConfig.port = 1;
    auto redis = biteredis::RedisFactory::create(redisConfig);
    auto files = std::make_shared<FileData>(_database, redis);
    auto worksheets = std::make_shared<WorksheetData>(_database, redis);
    FileBusiness business(files, worksheets, _channels);
    expectError([&] { business.saveFileInfo(_userId, "提交成功.xlsx", 10, "xlsx"); },
                ErrorCode::FILE_CACHE_INVALIDATION_ERROR);
    const auto committed = _fileData->getFileListByUserId(_userId);
    ASSERT_EQ(committed.size(), 1U);
    _fileIds.push_back(committed.front()._fileId);
    EXPECT_EQ(committed.front()._fileName, "提交成功.xlsx");
}

TEST_F(FileBusinessTest, ConcurrentUploadsNeverReplaceTheWinningContent) {
    startFastDfs();
    startDependencies();
    const std::string content = makeWorkbook();
    const auto id = _business->saveFileInfo(_userId, "并发.xlsx", content.size(), ".xlsx");
    _fileIds.push_back(id);
    auto upload = [&] {
        try {
            _business->uploadFile(_userId, id, content, "concurrent");
            return ErrorCode::SUCCESS;
        } catch (const chat2Data::Chat2DataException& error) {
            return error.getErrorCode();
        }
    };
    auto first = std::async(std::launch::async, upload);
    auto second = std::async(std::launch::async, upload);
    const auto firstCode = first.get();
    const auto secondCode = second.get();
    EXPECT_NE(firstCode == ErrorCode::SUCCESS, secondCode == ErrorCode::SUCCESS);
    const auto rejected = firstCode == ErrorCode::SUCCESS ? secondCode : firstCode;
    EXPECT_TRUE(rejected == ErrorCode::FILE_ALREADY_UPLOADED || rejected == ErrorCode::FILE_CONCURRENT_MODIFICATION);
    EXPECT_EQ(_business->downloadFile(_userId, id), content);
    EXPECT_EQ(_worksheetData->getWorksheetsByFileId(id).size(), 2U);
}

}  // namespace test
}  // namespace fileService
