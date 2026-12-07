#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <system_error>
#include <vector>

#include <OpenXLSX/OpenXLSX.hpp>
#include <bite_scaffold/fdfs.h>
#include <bite_scaffold/log.h>
#include <gflags/gflags.h>

#include "excelParser.h"
#include "testSupport.h"
#include "utils.h"

namespace excelParserService {
namespace test {

void WorkbookTest::SetUp() {
    static const bool INITIALIZED = [] {
        bitelog::log_settings settings;
        settings.level = spdlog::level::warn;
        bitelog::bitelog_init(settings);
#if defined(__SANITIZE_ADDRESS__)
        gflags::SetCommandLineOption("usercode_in_pthread", "true");
#endif
        return true;
    }();
    (void)INITIALIZED;
    _directory = (std::filesystem::temp_directory_path() / ("excelParserTest_" + chat2Data::Utils::uuid())).string();
    std::filesystem::create_directories(_directory);
    _filePath = (std::filesystem::path(_directory) / "工作簿.xlsx").string();
    _parser = std::make_shared<ExcelParser>();

    OpenXLSX::XLDocument document;
    document.create(_filePath, OpenXLSX::XLDoNotOverwrite);
    auto worksheet = document.workbook().worksheet("Sheet1");
    worksheet.setName("数据");
    const std::vector<std::string> headers = {"编号", "金额", "启用", "日期", "备注"};
    const std::vector<std::string> dates = {"2024-02-29", "2024/03/01", "03.02.2024"};
    for (std::size_t columnIndex = 0; columnIndex < headers.size(); ++columnIndex) {
        worksheet.cell(1, static_cast<std::uint16_t>(columnIndex + 1)).value() = headers[columnIndex];
    }
    for (std::size_t rowIndex = 0; rowIndex < dates.size(); ++rowIndex) {
        const auto rowNumber = static_cast<std::uint32_t>(rowIndex + 2);
        worksheet.cell(rowNumber, 1).value() = static_cast<std::int64_t>(rowIndex + 1);
        worksheet.cell(rowNumber, 2).value() = static_cast<double>(rowIndex + 1) * 1.25;
        worksheet.cell(rowNumber, 3).value() = rowIndex != 1;
        worksheet.cell(rowNumber, 4).value() = dates[rowIndex];
        worksheet.cell(rowNumber, 5).value() = rowIndex == 0 ? "中文,\"引号\"\n换行" : "N/A";
    }
    document.workbook().addWorksheet("空表");
    document.save();
    document.close();
    std::ifstream input(_filePath, std::ios::binary);
    ASSERT_TRUE(input);
    _fileContent.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    ASSERT_FALSE(_fileContent.empty());
}

void WorkbookTest::TearDown() {
    std::error_code error;
    std::filesystem::remove_all(_directory, error);
    EXPECT_FALSE(error) << error.message();
}

FastDfsFile::FastDfsFile(const std::string& content) {
    const auto fileId = bitefdfs::FDFSClient::upload_from_buff(content);
    if (!fileId) {
        throw std::runtime_error("FastDFS 样例上传失败，请检查 FDFS_TEST_TRACKER 和 Storage");
    }
    _fileId = *fileId;
}

FastDfsFile::~FastDfsFile() {
    EXPECT_TRUE(bitefdfs::FDFSClient::remove(_fileId)) << "清理测试上传失败: " << _fileId;
}

const std::string& FastDfsFile::getId() const {
    return _fileId;
}

FastDFSConfig fastDfsTestConfig() {
    FastDFSConfig config;
    const char* tracker = std::getenv("FDFS_TEST_TRACKER");
    config._trackers = {tracker ? tracker : "dev-tracker:22122"};
    config._connectTimeout = 2;
    config._networkTimeout = 3;
    return config;
}

void FastDfsWorkbookTest::SetUpTestSuite() {
    const FastDFSConfig config = fastDfsTestConfig();
    bitefdfs::fdfs_settings settings;
    settings.trackers = config._trackers;
    settings.connect_timeout = config._connectTimeout;
    settings.network_timeout = config._networkTimeout;
    bitefdfs::FDFSClient::init(settings);
}

void FastDfsWorkbookTest::TearDownTestSuite() {
    bitefdfs::FDFSClient::destroy();
}

void FastDfsWorkbookTest::SetUp() {
    WorkbookTest::SetUp();
    if (HasFatalFailure()) {
        return;
    }
    _uploadedFile = std::make_unique<FastDfsFile>(_fileContent);
    _fdfsFileId = _uploadedFile->getId();
}

void FastDfsWorkbookTest::TearDown() {
    _uploadedFile.reset();
    WorkbookTest::TearDown();
}

void expectError(const std::function<void()>& operation, chat2Data::ErrorCode expected) {
    try {
        operation();
        FAIL() << "没有抛出预期项目异常";
    } catch (const chat2Data::Chat2DataException& error) {
        EXPECT_EQ(error.getErrorCode(), expected);
    }
}

}  // namespace test
}  // namespace excelParserService
