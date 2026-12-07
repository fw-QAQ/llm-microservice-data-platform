#include <system_error>

#include <bite_scaffold/log.h>

#include "errorHandler.h"
#include "temporaryExcelFile.h"
#include "utils.h"

namespace excelParserService {

TemporaryExcelFile::TemporaryExcelFile(const std::string& rootDirectory) {
    try {
        //1.先准备路径再创建请求目录，避免构造中的字符串分配异常遗留已创建的目录
        const std::filesystem::path root = rootDirectory.empty()
            ? std::filesystem::temp_directory_path() / "chat2DataExcelParser"
            : std::filesystem::path(rootDirectory);
        _directory = root / chat2Data::Utils::uuid();
        _filePath = (_directory / "workbook.xlsx").string();
        std::filesystem::create_directories(root);

        //2.原子创建本请求的独占目录；若已存在直接失败，不覆盖或删除其他请求的资源
        if (!std::filesystem::create_directory(_directory)) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_TEMP_FILE_ERROR);
        }
    } catch (const chat2Data::Chat2DataException&) {
        throw;
    } catch (const std::exception& error) {
        ERR("创建 Excel 临时目录失败: reason={}", error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_TEMP_FILE_ERROR);
    }
}

TemporaryExcelFile::~TemporaryExcelFile() noexcept {
    try {
        remove();
    } catch (...) {
        ERR("清理 Excel 请求临时目录失败: directory={}", _directory.string());
    }
}

const std::string& TemporaryExcelFile::getPath() const {
    return _filePath;
}

void TemporaryExcelFile::remove() {
    if (_directory.empty()) {
        return;
    }
    std::error_code error;
    std::filesystem::remove_all(_directory, error);
    if (error) {
        ERR("删除 Excel 临时目录失败: directory={}, reason={}", _directory.string(), error.message());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_TEMP_FILE_ERROR);
    }
    _directory.clear();
}

}  // namespace excelParserService
