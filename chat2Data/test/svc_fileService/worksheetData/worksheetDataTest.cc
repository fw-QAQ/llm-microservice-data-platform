#include <odb/mysql/exceptions.hxx>
#include <odb/transaction.hxx>

#include "testSupport.h"
#include "worksheetEntity-odb.hxx"

namespace fileService {
namespace test {

using WorksheetDataTest = DataTest;
using chat2Data::ErrorCode;

TEST_F(WorksheetDataTest, SavesAndReplacesCompleteMappingInWorkbookOrder) {
    const auto file = makeFile();
    WorksheetInfo first;
    first._fileId = file._fileId;
    first._worksheetName = "数据";
    first._dbTableName = "数据_unique";
    WorksheetInfo second;
    second._fileId = file._fileId;
    second._worksheetName = "空表";
    second._dbTableName = "空表_unique";
    _worksheetData->saveWorksheets(file._fileId, {first, second});
    auto list = _worksheetData->getWorksheetsByFileId(file._fileId);
    ASSERT_EQ(list.size(), 2U);
    EXPECT_EQ(list.front()._worksheetName, first._worksheetName);
    _worksheetData->saveWorksheets(file._fileId, {second});
    list = _worksheetData->getWorksheetsByFileId(file._fileId);
    ASSERT_EQ(list.size(), 1U);
    EXPECT_EQ(list.front()._worksheetName, second._worksheetName);
    _worksheetData->saveWorksheets(file._fileId, {});
    EXPECT_TRUE(_worksheetData->getWorksheetsByFileId(file._fileId).empty());
}

TEST_F(WorksheetDataTest, DuplicateBatchRollsBackRemovalOfPreviousMapping) {
    const auto file = makeFile();
    WorksheetInfo original;
    original._fileId = file._fileId;
    original._worksheetName = "原工作表";
    original._dbTableName = "original_table";
    _worksheetData->saveWorksheets(file._fileId, {original});
    WorksheetInfo duplicate;
    duplicate._fileId = file._fileId;
    duplicate._worksheetName = "重复";
    duplicate._dbTableName = "new_table";
    expectError([&] { _worksheetData->saveWorksheets(file._fileId, {duplicate, duplicate}); },
                ErrorCode::FILE_DUPLICATE_DATA);
    const auto saved = _worksheetData->getWorksheetsByFileId(file._fileId);
    ASSERT_EQ(saved.size(), 1U);
    EXPECT_EQ(saved.front()._dbTableName, original._dbTableName);
}

TEST_F(WorksheetDataTest, GeneratedForeignKeyRejectsOrphanAndCascadesActualDatabaseDeletion) {
    const auto file = makeFile();
    WorksheetInfo mapping;
    mapping._fileId = file._fileId;
    mapping._worksheetName = "映射";
    mapping._dbTableName = "mapped_table";
    _worksheetData->saveWorksheets(file._fileId, {mapping});
    ASSERT_EQ(_worksheetData->getWorksheetsByFileId(file._fileId).size(), 1U);
    ASSERT_TRUE(_fileData->deleteFileInfoById(file._fileId, ""));
    EXPECT_TRUE(_worksheetData->getWorksheetsByFileId(file._fileId).empty());
    // 直接绕过数据层插入孤儿实体，确认真正生效的是数据库外键，而非业务层手动删除。
    EXPECT_THROW({
        odb::transaction trans(_database->begin());
        WorksheetEntity orphan;
        orphan.setFileId("nonexistent-file");
        orphan.setWorksheetName("孤儿");
        orphan.setDbTableName("orphan_table");
        _database->persist(orphan);
        trans.commit();
    }, odb::mysql::database_exception);
}

TEST_F(WorksheetDataTest, MappingWriteRequiresExistingParent) {
    expectError([&] { _worksheetData->saveWorksheets("missing-file", {}); }, ErrorCode::FILE_NOT_FOUND);
}

TEST_F(WorksheetDataTest, CacheDistinguishesMissingFromEmptyAndPreservesMappings) {
    const auto file = makeFile();
    EXPECT_FALSE(_worksheetData->getWorksheetsFromCache(file._fileId));
    _worksheetData->updateWorksheetCache(file._fileId, {});
    auto cached = _worksheetData->getWorksheetsFromCache(file._fileId);
    ASSERT_TRUE(cached);
    EXPECT_TRUE(cached->empty());
    WorksheetInfo mapping;
    mapping._fileId = file._fileId;
    mapping._worksheetName = "中文 \"工作表\"";
    mapping._dbTableName = "actual_table";
    _worksheetData->updateWorksheetCache(file._fileId, {mapping});
    cached = _worksheetData->getWorksheetsFromCache(file._fileId);
    ASSERT_TRUE(cached);
    ASSERT_EQ(cached->size(), 1U);
    EXPECT_EQ(cached->front()._worksheetName, mapping._worksheetName);
    EXPECT_EQ(cached->front()._fileId, file._fileId);
    EXPECT_GT(_redis->ttl("worksheet:" + file._fileId), 259190);
    EXPECT_LE(_redis->ttl("worksheet:" + file._fileId), 259200);
    _redis->expire("worksheet:" + file._fileId, 5);
    ASSERT_TRUE(_worksheetData->getWorksheetsFromCache(file._fileId));
    EXPECT_LE(_redis->ttl("worksheet:" + file._fileId), 5);
    _worksheetData->deleteWorksheetCache(file._fileId);
    _worksheetData->deleteWorksheetCache(file._fileId);
}

TEST_F(WorksheetDataTest, CacheJsonCommandAndMysqlFailuresAreExplicit) {
    const auto file = makeFile();
    _worksheetData->updateWorksheetCache(file._fileId, {});
    _redis->hset("worksheet:" + file._fileId, "worksheets", "{broken");
    expectError([&] { _worksheetData->getWorksheetsFromCache(file._fileId); }, ErrorCode::FILE_CACHE_FORMAT_ERROR);
    _worksheetData->deleteWorksheetCache(file._fileId);
    _redis->set("worksheet:" + file._fileId, "wrong-type");
    expectError([&] { _worksheetData->getWorksheetsFromCache(file._fileId); }, ErrorCode::FILE_REDIS_ERROR);
    auto config = _mysqlConfig;
    config.host = "127.0.0.1";
    config.port = 1;
    WorksheetData unavailable(biteodb::DBFactory::mysql(config), _redis);
    expectError([&] { unavailable.getWorksheetsByFileId(file._fileId); }, ErrorCode::FILE_MYSQL_ERROR);
    expectError([&] { WorksheetData invalid(_database, nullptr); }, ErrorCode::FILE_INVALID_ARGUMENT);
}

}  // namespace test
}  // namespace fileService
