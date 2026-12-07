#include <filesystem>
#include <fstream>
#include <future>

#include "excelParser.h"
#include "excelParserBusiness.h"
#include "testSupport.h"

namespace excelParserService {
namespace test {
namespace {

TEST_F(WorkbookTest, BuildsStructuredProtoAndCountsOnlyDataRows) {
    ExcelParserBusiness business;
    EXPECT_EQ(business.getWorksheets(_fdfsFileId, _fileContent), (std::vector<std::string>{"数据", "空表"}));
    const auto result = business.parseExcel(_fdfsFileId, _fileContent, {"数据", "空表"});
    ASSERT_EQ(result.size(), 2U);
    const auto& sheet = result[0];
    EXPECT_EQ(sheet.name(), "数据");
    EXPECT_EQ(sheet.total_rows(), 3);
    EXPECT_EQ(sheet.total_cols(), 5);
    ASSERT_EQ(sheet.columns_size(), 5);
    EXPECT_EQ(sheet.columns(0).name(), "编号");
    EXPECT_EQ(sheet.columns(0).type(), "BIGINT");
    EXPECT_EQ(sheet.columns(3).type(), "DATE");
    ASSERT_EQ(sheet.rows_size(), 3);
    EXPECT_EQ(sheet.rows(0).cells_size(), 5);
    EXPECT_EQ(sheet.rows(0).cells(0).value(), "1");
    EXPECT_EQ(sheet.rows(0).cells(0).type(), "Integer");
    EXPECT_EQ(sheet.rows(0).cells(2).value(), "1");
    EXPECT_EQ(sheet.rows(0).cells(2).type(), "Boolean");
    EXPECT_EQ(sheet.rows(0).cells(3).type(), "String");
    EXPECT_EQ(sheet.rows(0).cells(4).value(), "中文,\"引号\"\n换行");
    EXPECT_EQ(result[1].total_rows(), 0);
    EXPECT_EQ(result[1].total_cols(), 0);
    EXPECT_EQ(result[1].columns_size(), 0);
    EXPECT_EQ(result[1].rows_size(), 0);
}

TEST_F(WorkbookTest, ParsesAllSheetsOrKeepsRequestedOrder) {
    ExcelParserBusiness business;
    const auto all = business.parseExcel(_fdfsFileId, _fileContent, {});
    ASSERT_EQ(all.size(), 2U);
    EXPECT_EQ(all[0].name(), "数据");
    EXPECT_EQ(all[1].name(), "空表");
    const auto ordered = business.parseExcel(_fdfsFileId, _fileContent, {"空表", "数据", "空表"});
    ASSERT_EQ(ordered.size(), 3U);
    EXPECT_EQ(ordered[0].name(), "空表");
    EXPECT_EQ(ordered[1].name(), "数据");
    EXPECT_EQ(ordered[2].name(), "空表");
}

TEST_F(WorkbookTest, PreservesParserErrorsWithInternallyCreatedParser) {
    ExcelParserBusiness business;
    expectError([&] { business.getWorksheets("", _fileContent); }, chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
    expectError([&] { business.parseExcel(_fdfsFileId, _fileContent, {"不存在"}); },
        chat2Data::ErrorCode::EXCEL_WORKSHEET_NOT_FOUND);
    expectError([&] { business.parseExcel(_fdfsFileId, "not a zip", {}); },
        chat2Data::ErrorCode::EXCEL_FILE_OPEN_ERROR);
}

TEST_F(WorkbookTest, ParsesReceivedContentAfterCallerFileWasDeletedAndCleansTemporaryFiles) {
    const std::string tempRoot = _directory + "/requests";
    ExcelParserBusiness business(tempRoot);
    ASSERT_TRUE(std::filesystem::remove(_filePath));
    EXPECT_EQ(business.getWorksheets(_fdfsFileId, _fileContent).size(), 2U);
    EXPECT_TRUE(std::filesystem::is_empty(tempRoot));
    const auto result = business.parseExcel(_fdfsFileId, _fileContent, {"数据"});
    ASSERT_EQ(result.size(), 1U);
    EXPECT_EQ(result[0].total_rows(), 3);
    EXPECT_TRUE(std::filesystem::is_empty(tempRoot));
}

TEST_F(WorkbookTest, CleansTemporaryFilesOnParsingFailures) {
    const std::string tempRoot = _directory + "/requests";
    ExcelParserBusiness business(tempRoot);
    expectError([&] { business.parseExcel(_fdfsFileId, _fileContent, {"不存在"}); },
        chat2Data::ErrorCode::EXCEL_WORKSHEET_NOT_FOUND);
    EXPECT_TRUE(std::filesystem::is_empty(tempRoot));
    expectError([&] { business.getWorksheets(_fdfsFileId, "invalid zip"); },
        chat2Data::ErrorCode::EXCEL_FILE_OPEN_ERROR);
    EXPECT_TRUE(std::filesystem::is_empty(tempRoot));
    expectError([&] { business.parseExcel(_fdfsFileId, "PK\x03\x04", {}); },
        chat2Data::ErrorCode::EXCEL_FILE_OPEN_ERROR);
    EXPECT_TRUE(std::filesystem::is_empty(tempRoot));
}

TEST_F(WorkbookTest, RejectsEmptyContentAndInvalidIdsBeforeCreatingAnyFiles) {
    const std::string tempRoot = _directory + "/requests";
    ExcelParserBusiness business(tempRoot);
    expectError([&] { business.parseExcel("", _fileContent, {}); }, chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
    expectError([&] { business.parseExcel(_fdfsFileId, "", {}); }, chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
    expectError([&] { business.getWorksheets(std::string("id\0suffix", 9), _fileContent); },
        chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
    EXPECT_FALSE(std::filesystem::exists(tempRoot));
}

TEST_F(WorkbookTest, ReportsUnusableTemporaryRootWithoutChangingExistingFiles) {
    const std::string tempRoot = _directory + "/rootIsFile";
    std::ofstream(tempRoot) << "keep this file";
    ExcelParserBusiness business(tempRoot);
    expectError([&] { business.getWorksheets(_fdfsFileId, _fileContent); },
        chat2Data::ErrorCode::EXCEL_TEMP_FILE_ERROR);
    EXPECT_TRUE(std::filesystem::is_regular_file(tempRoot));
    EXPECT_EQ(std::filesystem::file_size(tempRoot), 14U);
}

TEST_F(WorkbookTest, ConcurrentRequestsForSameIdHaveIndependentFilesAndLeaveNoRequestDirectories) {
    const std::string tempRoot = _directory + "/requests";
    ExcelParserBusiness business(tempRoot);
    std::vector<std::future<int>> requests;
    for (int index = 0; index < 4; ++index) {
        requests.push_back(std::async(std::launch::async, [&] {
            const auto result = business.parseExcel(_fdfsFileId, _fileContent, {"数据"});
            return result[0].total_rows();
        }));
    }
    for (auto& request : requests) {
        EXPECT_EQ(request.get(), 3);
    }
    EXPECT_TRUE(std::filesystem::is_empty(tempRoot));
}

TEST_F(WorkbookTest, ProtocolMatchesApprovedNamesAndFieldNumbers) {
    namespace rpc = chat2Data::excelParseService;
    const auto& getField = *rpc::GetWorksheetsRequest::descriptor()->FindFieldByName("fdfs_file_id");
    const auto& parseField = *rpc::ParseExcelRequest::descriptor()->FindFieldByName("fdfs_file_id");
    EXPECT_EQ(getField.number(), 2);
    EXPECT_EQ(parseField.number(), 2);
    EXPECT_EQ(rpc::GetWorksheetsRequest::descriptor()->FindFieldByName("file_path"), nullptr);
    EXPECT_EQ(rpc::ParseExcelRequest::descriptor()->FindFieldByName("file_path"), nullptr);
    EXPECT_EQ(rpc::GetWorksheetsRequest::descriptor()->FindFieldByName("file_content")->type(),
        google::protobuf::FieldDescriptor::TYPE_BYTES);
    EXPECT_EQ(rpc::ParseExcelRequest::descriptor()->FindFieldByName("file_content")->type(),
        google::protobuf::FieldDescriptor::TYPE_BYTES);
    EXPECT_EQ(rpc::ProtoColumnInfo::descriptor()->full_name(), "chat2Data.excelParseService.ProtoColumnInfo");
    EXPECT_EQ(rpc::ProtoCellData::descriptor()->full_name(), "chat2Data.excelParseService.ProtoCellData");
}

}  // namespace
}  // namespace test
}  // namespace excelParserService
