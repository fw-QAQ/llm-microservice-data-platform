#include <future>
#include <iterator>
#include <unordered_map>

#include <odb/transaction.hxx>

#include "chatSessionData.h"
#include "fileInfoEntity-odb.hxx"
#include "testSupport.h"

namespace fileService {
namespace test {

using FileDataTest = DataTest;
using chat2Data::ErrorCode;

TEST_F(FileDataTest, SaveUpdatesByBusinessIdAndPreservesPrimaryKeyAndOwner) {
    auto file = makeFile();
    std::uint64_t primaryKey = 0;
    {
        odb::transaction trans(_database->begin());
        auto entity = _database->query_one<FileInfoEntity>(odb::query<FileInfoEntity>::fileId == file._fileId);
        ASSERT_TRUE(entity);
        primaryKey = entity->getId();
        trans.commit();
    }
    file._fileName = "更新.xlsx";
    file._fileSize = 99;
    _fileData->saveFileInfo(file);
    ASSERT_TRUE(_fileData->getFileInfoById(file._fileId));
    EXPECT_EQ(_fileData->getFileInfoById(file._fileId)->_fileName, "更新.xlsx");
    {
        odb::transaction trans(_database->begin());
        auto entity = _database->query_one<FileInfoEntity>(odb::query<FileInfoEntity>::fileId == file._fileId);
        EXPECT_EQ(entity->getId(), primaryKey);
        trans.commit();
    }
    file._userId = "other-user";
    expectError([&] { _fileData->saveFileInfo(file); }, ErrorCode::FILE_ACCESS_DENIED);
    EXPECT_EQ(_fileData->getFileInfoById(file._fileId)->_userId, _userId);
}

TEST_F(FileDataTest, FileListIsIsolatedAndSortedAndMissingQueryIsNormal) {
    auto first = makeFile("先上传.xlsx");
    auto second = makeFile("后上传.xlsx");
    second._uploadTime = first._uploadTime + 1;
    _fileData->saveFileInfo(second);
    auto other = makeFile("其他用户.xlsx");
    other._userId = "another-user";
    // 新记录直接按独立用户保存，不能通过更新改变既有归属。
    EXPECT_TRUE(_fileData->deleteFileInfoById(other._fileId, ""));
    _fileData->saveFileInfo(other);
    const auto list = _fileData->getFileListByUserId(_userId);
    ASSERT_EQ(list.size(), 2U);
    EXPECT_EQ(list.front()._fileId, second._fileId);
    EXPECT_FALSE(_fileData->getFileInfoById("missing-file"));
    EXPECT_TRUE(_fileData->getFileListByUserId("missing-user").empty());
}

TEST_F(FileDataTest, CacheRoundTripsJsonFieldsAndHasFixedThreeDayTtl) {
    const auto file = makeFile("中文 含空格.xlsx");
    EXPECT_FALSE(_fileData->getFileInfoFromCache(file._fileId));
    _fileData->updateFileCache(file);
    const auto cached = _fileData->getFileInfoFromCache(file._fileId);
    ASSERT_TRUE(cached);
    EXPECT_EQ(cached->_fileName, file._fileName);
    EXPECT_EQ(cached->_fileSize, file._fileSize);
    EXPECT_EQ(cached->_chatSessionId, "");
    const auto key = "file:" + file._fileId;
    std::unordered_map<std::string, std::string> fields;
    _redis->hgetall(key, std::inserter(fields, fields.end()));
    EXPECT_EQ(fields.size(), 8U);
    EXPECT_GT(_redis->ttl(key), 259190);
    EXPECT_LE(_redis->ttl(key), 259200);
    _redis->expire(key, 5);
    EXPECT_TRUE(_fileData->getFileInfoFromCache(file._fileId));
    EXPECT_LE(_redis->ttl(key), 5);
    _fileData->deleteFileCache(file._fileId);
    _fileData->deleteFileCache(file._fileId);
    EXPECT_FALSE(_fileData->getFileInfoFromCache(file._fileId));
}

TEST_F(FileDataTest, CorruptJsonAndRedisCommandErrorsAreNotCacheMisses) {
    const auto file = makeFile();
    _fileData->updateFileCache(file);
    _redis->hset("file:" + file._fileId, "fileName", "{broken");
    expectError([&] { _fileData->getFileInfoFromCache(file._fileId); }, ErrorCode::FILE_CACHE_FORMAT_ERROR);
    _fileData->deleteFileCache(file._fileId);
    _redis->set("file:" + file._fileId, "wrong-type");
    expectError([&] { _fileData->getFileInfoFromCache(file._fileId); }, ErrorCode::FILE_REDIS_ERROR);
}

// 两个上传竞争同一文件，后续变更存储 ID 应保留已经验证过的聊天入口。
TEST_F(FileDataTest, ConcurrentUploadsKeepFirstIdAndPartialUpdateKeepsChatAssociation) {
    //1.让两个请求同时尝试保存原文件，只能有一个写入成功。
    const auto file = makeFile();
    auto first = std::async(std::launch::async, [&] {
        return _fileData->updateFastDfsFileId(file._fileId, "first");
    });
    auto second = std::async(std::launch::async, [&] {
        return _fileData->updateFastDfsFileId(file._fileId, "second");
    });
    const bool firstUpdated = first.get();
    const bool secondUpdated = second.get();
    EXPECT_NE(firstUpdated, secondUpdated);

    //2.准备真实会话关联，再验证清空存储 ID 不影响聊天入口。
    aiService::ChatSessionData sessions(_database, _redis);
    aiService::ChatSessionInfo chat;
    chat._chatSessionId = "chat-session";
    chat._userId = _userId;
    chat._sessionType = "excel";
    sessions.saveChatSession(chat);
    sessions.updateSessionFile(chat, file._fileId);
    ASSERT_TRUE(_fileData->updateChatSessionId(file._fileId, chat._chatSessionId, _userId));
    EXPECT_TRUE(_fileData->updateFastDfsFileId(file._fileId, ""));
    EXPECT_EQ(_fileData->getFileInfoById(file._fileId)->_chatSessionId, "chat-session");

    //3.还原上传标识供删除会话时校验，清理关联后继续验证文件并发删除保护。
    ASSERT_TRUE(_fileData->updateFastDfsFileId(file._fileId, "restored"));
    chat._fileId = file._fileId;
    ASSERT_TRUE(sessions.deleteChatSessionById(chat));
    ASSERT_TRUE(_fileData->updateFastDfsFileId(file._fileId, ""));
    EXPECT_FALSE(_fileData->deleteFileInfoById(file._fileId, "stale-id"));
    EXPECT_TRUE(_fileData->deleteFileInfoById(file._fileId, ""));
    EXPECT_FALSE(_fileData->updateFastDfsFileId(file._fileId, "late-upload"));
    EXPECT_FALSE(_fileData->updateChatSessionId(file._fileId, chat._chatSessionId, _userId));
}

TEST_F(FileDataTest, MysqlFailureIsReportedAndNullDependencyIsRejected) {
    auto config = _mysqlConfig;
    config.host = "127.0.0.1";
    config.port = 1;
    FileData unavailable(biteodb::DBFactory::mysql(config), _redis);
    expectError([&] { unavailable.getFileInfoById("file"); }, ErrorCode::FILE_MYSQL_ERROR);
    expectError([&] { unavailable.getFileListByUserId(_userId); }, ErrorCode::FILE_MYSQL_ERROR);
    expectError([&] { FileData invalid(nullptr, _redis); }, ErrorCode::FILE_INVALID_ARGUMENT);
}

}  // namespace test
}  // namespace fileService
