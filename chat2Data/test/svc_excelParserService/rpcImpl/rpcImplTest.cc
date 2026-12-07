#include <fstream>
#include <iterator>

#include <OpenXLSX/OpenXLSX.hpp>

#include "excelParser.h"
#include "excelParserBusiness.h"
#include "excelParserServiceImpl.h"
#include "testSupport.h"

namespace excelParserService {
namespace test {
namespace {

class CountingClosure : public google::protobuf::Closure {
public:
    void Run() override { ++_calls; }
    int _calls = 0;  // 同步调用结束后由测试检查的完成次数。
};

TEST_F(WorkbookTest, ReturnsNamesClearsOldResponseAndCompletesExactlyOnce) {
    auto business = std::make_shared<ExcelParserBusiness>();
    ExcelParserServiceImpl service(business);
    chat2Data::excelParseService::GetWorksheetsRequest request;
    request.set_request_id("names-id");
    request.set_fdfs_file_id(_fdfsFileId);
    request.set_file_content(_fileContent);
    chat2Data::excelParseService::GetWorksheetsResponse response;
    response.set_error_code(999);
    response.set_error_msg("旧错误");
    response.add_worksheets("旧工作表");
    CountingClosure closure;
    service.GetWorksheets(nullptr, &request, &response, &closure);
    EXPECT_EQ(closure._calls, 1);
    EXPECT_EQ(response.request_id(), "names-id");
    EXPECT_EQ(response.error_code(), 0);
    EXPECT_TRUE(response.error_msg().empty());
    ASSERT_EQ(response.worksheets_size(), 2);
    EXPECT_EQ(response.worksheets(0), "数据");
    EXPECT_EQ(response.worksheets(1), "空表");

    request.set_fdfs_file_id("");
    service.GetWorksheets(nullptr, &request, &response, nullptr);
    EXPECT_EQ(response.error_code(), static_cast<int>(chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT));
    EXPECT_EQ(response.request_id(), "names-id");
    EXPECT_EQ(response.worksheets_size(), 0);
    EXPECT_FALSE(response.error_msg().empty());
    request.set_fdfs_file_id(_fdfsFileId);
    request.clear_file_content();
    service.GetWorksheets(nullptr, &request, &response, nullptr);
    EXPECT_EQ(response.error_code(), static_cast<int>(chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT));
    EXPECT_EQ(response.worksheets_size(), 0);
    request.set_file_content(_fileContent);
    service.GetWorksheets(nullptr, &request, &response, nullptr);
    EXPECT_EQ(response.error_code(), 0);
    EXPECT_TRUE(response.error_msg().empty());
}

TEST_F(WorkbookTest, ReturnsStructuredDataAndDoesNotReturnPartialResultsOnFailure) {
    auto business = std::make_shared<ExcelParserBusiness>();
    ExcelParserServiceImpl service(business);
    chat2Data::excelParseService::ParseExcelRequest request;
    request.set_request_id("parse-id");
    request.set_fdfs_file_id(_fdfsFileId);
    request.set_file_content(_fileContent);
    request.add_worksheets("数据");
    chat2Data::excelParseService::ParseExcelResponse response;
    CountingClosure closure;
    service.ParseExcel(nullptr, &request, &response, &closure);
    EXPECT_EQ(closure._calls, 1);
    EXPECT_EQ(response.error_code(), 0);
    EXPECT_EQ(response.request_id(), "parse-id");
    ASSERT_EQ(response.worksheets_size(), 1);
    EXPECT_EQ(response.worksheets(0).total_rows(), 3);
    EXPECT_EQ(response.worksheets(0).rows(0).cells(3).type(), "String");

    request.add_worksheets("不存在");
    service.ParseExcel(nullptr, &request, &response, &closure);
    EXPECT_EQ(closure._calls, 2);
    EXPECT_EQ(response.request_id(), "parse-id");
    EXPECT_EQ(response.error_code(), static_cast<int>(chat2Data::ErrorCode::EXCEL_WORKSHEET_NOT_FOUND));
    EXPECT_EQ(response.error_msg(), chat2Data::error2String(chat2Data::ErrorCode::EXCEL_WORKSHEET_NOT_FOUND));
    EXPECT_EQ(response.worksheets_size(), 0);
    request.clear_worksheets();
    service.ParseExcel(nullptr, &request, &response, nullptr);
    EXPECT_EQ(response.error_code(), 0);
    EXPECT_TRUE(response.error_msg().empty());
    EXPECT_EQ(response.worksheets_size(), 2);
}

TEST_F(WorkbookTest, ConvertsOpenAndParseErrorsAndRejectsMissingBusiness) {
    expectError([] { ExcelParserServiceImpl service(nullptr); }, chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
    auto business = std::make_shared<ExcelParserBusiness>();
    ExcelParserServiceImpl service(business);
    chat2Data::excelParseService::ParseExcelRequest request;
    request.set_request_id("failed-id");
    request.set_fdfs_file_id(_fdfsFileId);
    request.set_file_content("invalid zip");
    chat2Data::excelParseService::ParseExcelResponse response;
    CountingClosure closure;
    service.ParseExcel(nullptr, &request, &response, &closure);
    EXPECT_EQ(response.error_code(), static_cast<int>(chat2Data::ErrorCode::EXCEL_FILE_OPEN_ERROR));
    EXPECT_EQ(closure._calls, 1);

    OpenXLSX::XLDocument document;
    document.open(_filePath);
    document.workbook().worksheet("数据").cell("A1").value() = std::string("\xC0\x80", 2);
    document.save();
    document.close();
    std::ifstream input(_filePath, std::ios::binary);
    const std::string invalidContent((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    request.set_file_content(invalidContent);
    service.ParseExcel(nullptr, &request, &response, &closure);
    EXPECT_EQ(response.error_code(), static_cast<int>(chat2Data::ErrorCode::EXCEL_PARSE_ERROR));
    EXPECT_EQ(response.request_id(), "failed-id");
    EXPECT_EQ(response.worksheets_size(), 0);
    EXPECT_EQ(closure._calls, 2);
}

}  // namespace
}  // namespace test
}  // namespace excelParserService
