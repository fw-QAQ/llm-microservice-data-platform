#pragma once

#include <filesystem>
#include <string>

namespace excelParserService {

/** @brief 每次请求独占一个临时目录，只管理自己创建的资源，不访问或删除 FastDFS 文件。 */
class TemporaryExcelFile {
public:
    /**
     * @brief 创建唯一请求目录并准备固定的 workbook.xlsx 路径，不写入文件内容。
     * @param rootDirectory 管理者配置的临时根目录；空时使用系统临时目录下的 chat2DataExcelParser。
     * @throws chat2Data::Chat2DataException 目录创建失败或请求目录已存在时抛出 EXCEL_TEMP_FILE_ERROR。
     */
    explicit TemporaryExcelFile(const std::string& rootDirectory);
    /** @brief 异常路径自动回收本请求目录；删除失败记录日志，不覆盖原来的业务异常。 */
    ~TemporaryExcelFile() noexcept;
    TemporaryExcelFile(const TemporaryExcelFile&) = delete;
    TemporaryExcelFile& operator=(const TemporaryExcelFile&) = delete;

    /** @brief 返回解析器可读取的本机 .xlsx 路径；仅在本对象存活且尚未 remove 时有效。 */
    const std::string& getPath() const;
    /** @brief 显式删除请求目录及内容，成功后可重复调用；删除失败抛出 EXCEL_TEMP_FILE_ERROR。 */
    void remove();

private:
    std::filesystem::path _directory;  // 本请求独占的子目录，清理时不影响共享根目录或其他请求。
    std::string _filePath;  // 固定名称 workbook.xlsx，完全不使用请求中的文件 ID 拼接路径。
};

}  // namespace excelParserService
