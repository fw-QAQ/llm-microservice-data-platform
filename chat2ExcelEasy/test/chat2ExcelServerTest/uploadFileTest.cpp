#include "chat2ExcelServer.h"
#include <OpenXLSX/OpenXLSX.hpp>

#include <bite_scaffold/json_util.h>
#include <bite_scaffold/util.h>
#include <gflags/gflags.h>
#include <gtest/gtest.h>
#include <httplib.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <future>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

DECLARE_string(host);
DECLARE_int32(port);

namespace {
namespace fs = std::filesystem;

// 测试使用临时端口；预留 socket 必须经历监听和停止，才能由 httplib 正确回收。
int findUploadTestPort() {
    httplib::Server reservation;
    const int port = FLAGS_port == 0
        ? reservation.bind_to_any_port(FLAGS_host)
        : (reservation.bind_to_port(FLAGS_host, FLAGS_port) ? FLAGS_port : -1);
    if (port < 1) throw std::runtime_error("Cannot reserve an upload test port");
    std::thread listener([&reservation] { reservation.listen_after_bind(); });
    reservation.wait_until_ready();
    reservation.stop();
    listener.join();
    return port;
}

// 同时校验响应结构，防止仅检查 HTTP 200 却忽略上传是否成功。
std::string parseFileId(const httplib::Response& response) {
    Json::Value result;
    std::string error;
    if (!bitejson::unserialize(response.body, &result, &error)
        || !result["success"].isBool() || !result["success"].asBool()
        || !result["result"]["fileId"].isString()) {
        throw std::runtime_error("Invalid upload success response");
    }
    const auto fileId = result["result"]["fileId"].asString();
    if (fileId.empty() || !std::all_of(fileId.begin(), fileId.end(),
        [](unsigned char ch) { return ch >= '0' && ch <= '9'; })) {
        throw std::runtime_error("Upload ID must be a timestamp-based numeric string");
    }
    return fileId;
}

// 每个测试独占临时目录，不触碰项目或用户已上传的 Excel 文件。
class UploadFileTest : public ::testing::Test {
protected:
    void SetUp() override {
        for (int attempt = 0; attempt < 8 && !ownsRoot; ++attempt) {
            testRoot = fs::temp_directory_path() / ("chat2excel-upload-test-" + biteutil::Random::code());
            ownsRoot = fs::create_directory(testRoot);
        }
        ASSERT_TRUE(ownsRoot);
        uploadDirectory = testRoot / "excelFile";
        port = findUploadTestPort();
        server = std::make_unique<Chat2ExcelServer>(FLAGS_host, port, uploadDirectory.u8string());
        ASSERT_TRUE(server->startServer());
    }

    void TearDown() override {
        server.reset();
        if (ownsRoot) {
            std::error_code error;
            fs::remove_all(testRoot, error);
        }
    }

    httplib::Result upload(const std::string& target, const std::string& body,
                          const char* contentType = "application/octet-stream") const {
        httplib::Client client(FLAGS_host, port);
        client.set_connection_timeout(1);
        client.set_read_timeout(3);
        return client.Post(target, body, contentType);
    }

    fs::path testRoot;
    fs::path uploadDirectory;
    bool ownsRoot = false;
    int port = 0;
    std::unique_ptr<Chat2ExcelServer> server;
};

TEST_F(UploadFileTest, SavesBinaryContentAndCreatesMapping) {
    EXPECT_FALSE(fs::exists(uploadDirectory));
    const char bytes[] = {'P', 'K', 3, 4, '\0', static_cast<char>(0xff), 'x', '\r', '\n'};
    const std::string body(bytes, sizeof(bytes));
    auto result = upload("/api/uploadFile?fileName=%E6%8A%A5%E8%A1%A8.xlsx", body);
    ASSERT_TRUE(result);
    ASSERT_EQ(result->status, 200);
    EXPECT_EQ(result->get_header_value("Content-Type"), "application/json; charset=utf-8");
    const auto fileId = parseFileId(*result);
    const auto path = server->getFilePath(fileId);
    ASSERT_TRUE(path.has_value());
    EXPECT_EQ(fs::u8path(*path).parent_path().parent_path(), uploadDirectory);
    EXPECT_EQ(fs::u8path(*path).filename().u8string(), u8"报表.xlsx");
    std::string stored;
    ASSERT_TRUE(biteutil::FUTIL::read(*path, stored));
    EXPECT_EQ(stored, body);
    EXPECT_FALSE(server->getFilePath("unknown-id").has_value());
}

TEST_F(UploadFileTest, RejectsInvalidRequestsWithoutCreatingUploadFiles) {
    struct InvalidUpload {
        const char* target;
        const char* body;
        const char* contentType;
        int status;
    };
    const InvalidUpload requests[] = {
        {"/api/uploadFile", "data", "application/octet-stream", 400},
        {"/api/uploadFile?fileName=", "data", "application/octet-stream", 400},
        {"/api/uploadFile?fileName=..%2Foutside.xlsx", "data", "application/octet-stream", 400},
        {"/api/uploadFile?fileName=..%5Coutside.xlsx", "data", "application/octet-stream", 400},
        {"/api/uploadFile?fileName=data.txt", "data", "application/octet-stream", 400},
        {"/api/uploadFile?fileName=data%00.xlsx", "data", "application/octet-stream", 400},
        {"/api/uploadFile?fileName=data.xlsx&fileName=other.xlsx", "data", "application/octet-stream", 400},
        {"/api/uploadFile?fileName=data.xlsx", "", "application/octet-stream", 400},
        {"/api/uploadFile?fileName=data.xlsx", "data", "application/json", 415},
    };
    for (const auto& request : requests) {
        SCOPED_TRACE(request.target);
        auto response = upload(request.target, request.body, request.contentType);
        ASSERT_TRUE(response);
        EXPECT_EQ(response->status, request.status);
        Json::Value result;
        std::string error;
        ASSERT_TRUE(bitejson::unserialize(response->body, &result, &error));
        EXPECT_EQ(result["success"], Json::Value(false));
        EXPECT_TRUE(result["error"].isString());
    }
    EXPECT_FALSE(fs::exists(uploadDirectory));
}

TEST_F(UploadFileTest, ConcurrentSameNameUploadsHaveDistinctIdsAndContents) {
    std::vector<std::future<httplib::Result>> requests;
    for (int i = 0; i < 6; ++i) {
        requests.emplace_back(std::async(std::launch::async, [this, i] {
            return upload("/api/uploadFile?fileName=same.XLSX", "binary-data-" + std::to_string(i),
                          "APPLICATION/OCTET-STREAM; charset=binary");
        }));
    }
    std::set<std::string> fileIds;
    for (int i = 0; i < 6; ++i) {
        auto response = requests[i].get();
        ASSERT_TRUE(response);
        ASSERT_EQ(response->status, 200);
        const auto fileId = parseFileId(*response);
        EXPECT_TRUE(fileIds.insert(fileId).second);
        const auto path = server->getFilePath(fileId);
        ASSERT_TRUE(path.has_value());
        std::string stored;
        ASSERT_TRUE(biteutil::FUTIL::read(*path, stored));
        EXPECT_EQ(stored, "binary-data-" + std::to_string(i));
    }
}

TEST_F(UploadFileTest, MappingSurvivesStopAndRestartOfSameInstance) {
    auto first = upload("/api/uploadFile?fileName=data.xlsx", "first-file");
    ASSERT_TRUE(first);
    ASSERT_EQ(first->status, 200);
    const auto firstId = parseFileId(*first);
    const auto firstPath = server->getFilePath(firstId);
    server->stopServer();
    ASSERT_TRUE(server->startServer());
    EXPECT_EQ(server->getFilePath(firstId), firstPath);
    auto second = upload("/api/uploadFile?fileName=data.xlsx", "second-file");
    ASSERT_TRUE(second);
    ASSERT_EQ(second->status, 200);
    EXPECT_NE(parseFileId(*second), firstId);
}

TEST_F(UploadFileTest, StorageFailureReturnsJsonAndPreservesExistingFile) {
    ASSERT_TRUE(biteutil::FUTIL::write(uploadDirectory.u8string(), "existing-file"));
    auto response = upload("/api/uploadFile?fileName=data.xlsx", "data");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 500);
    Json::Value result;
    std::string error;
    ASSERT_TRUE(bitejson::unserialize(response->body, &result, &error));
    EXPECT_EQ(result["success"], Json::Value(false));
    std::string stored;
    ASSERT_TRUE(biteutil::FUTIL::read(uploadDirectory.u8string(), stored));
    EXPECT_EQ(stored, "existing-file");
}

TEST_F(UploadFileTest, ParseExcelFileMatchesDocumentWorksheetOrderAndFormat) {
    const auto inputPath = testRoot / "classes.xlsx";
    {
        OpenXLSX::XLDocument document;
        document.create(inputPath.u8string(), OpenXLSX::XLDoNotOverwrite);
        auto workbook = document.workbook();
        workbook.worksheet("Sheet1").setName(u8"计算机1班");
        workbook.addWorksheet(u8"计算机2班");
        const std::vector<std::string> headers{u8"学生姓名", u8"年龄", u8"性别", u8"C语言成绩"};
        const std::vector<std::vector<std::string>> names{
            {u8"张三", u8"李四", u8"王五"}, {u8"赵六", u8"王二", u8"王二"}};
        const int scores[2][3] = {{90, 85, 95}, {80, 90, 85}};
        for (std::size_t index = 0; index < 2; ++index) {
            auto worksheet = workbook.worksheet(index == 0 ? u8"计算机1班" : u8"计算机2班");
            for (std::size_t column = 0; column < headers.size(); ++column) {
                worksheet.cell(1, static_cast<std::uint16_t>(column + 1)).value() = headers[column];
            }
            for (std::size_t row = 0; row < 3; ++row) {
                const auto rowNumber = static_cast<std::uint32_t>(row + 2);
                worksheet.cell(rowNumber, 1).value() = names[index][row];
                worksheet.cell(rowNumber, 2).value() = 18;
                worksheet.cell(rowNumber, 3).value() = u8"男";
                worksheet.cell(rowNumber, 4).value() = scores[index][row];
            }
        }
        document.save();
    }
    std::string binary;
    ASSERT_TRUE(biteutil::FUTIL::read(inputPath.u8string(), binary));
    auto uploaded = upload("/api/uploadFile?fileName=classes.xlsx", binary);
    ASSERT_TRUE(uploaded);
    ASSERT_EQ(uploaded->status, 200);
    const std::string expected =
        u8"worksheet1: 计算机1班\n"
        u8"学生姓名,年龄,性别,C语言成绩\n"
        u8"张三,18,男,90\n"
        u8"李四,18,男,85\n"
        u8"王五,18,男,95\n"
        u8"worksheet2: 计算机2班\n"
        u8"学生姓名,年龄,性别,C语言成绩\n"
        u8"赵六,18,男,80\n"
        u8"王二,18,男,90\n"
        u8"王二,18,男,85\n";
    EXPECT_EQ(server->parseExcelFile(parseFileId(*uploaded)), expected);
}

TEST_F(UploadFileTest, ParseExcelFileRejectsEmptyAndUnknownIds) {
    EXPECT_THROW(server->parseExcelFile(""), std::invalid_argument);
    EXPECT_THROW(server->parseExcelFile("unknown-id"), std::invalid_argument);
    EXPECT_FALSE(server->getFilePath("unknown-id").has_value());
}

TEST_F(UploadFileTest, ParseExcelFileReportsMissingStoredFile) {
    auto uploaded = upload("/api/uploadFile?fileName=missing.xlsx", "binary");
    ASSERT_TRUE(uploaded);
    ASSERT_EQ(uploaded->status, 200);
    const auto fileId = parseFileId(*uploaded);
    const auto path = server->getFilePath(fileId);
    ASSERT_TRUE(path.has_value());
    ASSERT_TRUE(fs::remove(fs::u8path(*path)));
    EXPECT_THROW(server->parseExcelFile(fileId), fs::filesystem_error);
}

TEST_F(UploadFileTest, ParseExcelFileRejectsCorruptWorkbook) {
    auto uploaded = upload("/api/uploadFile?fileName=corrupt.xlsx", "not-an-xlsx-workbook");
    ASSERT_TRUE(uploaded);
    ASSERT_EQ(uploaded->status, 200);
    EXPECT_THROW(server->parseExcelFile(parseFileId(*uploaded)), std::exception);
}
} // namespace
