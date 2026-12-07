#pragma once

#include <functional>
#include <memory>
#include <string>

#include <gtest/gtest.h>

#include "errorHandler.h"
#include "excelParserServer.h"

namespace excelParserService {

class ExcelParser;

namespace test {

/** @brief 为每个用例创建独立的中文路径工作簿，销毁时只清理本用例的临时目录。 */
class WorkbookTest : public testing::Test {
protected:
    /** @brief 初始化项目日志及测试 RPC 运行模式，生成“数据”和“空表”两个 worksheet。 */
    void SetUp() override;
    /** @brief 在用例自己的工作簿句柄及服务器释放后删除临时文件，不抛异常。 */
    void TearDown() override;

    std::string _directory;  // 本用例唯一的临时目录。
    std::string _filePath;  // 仅用于生成样例和测试本地解析器，不通过 RPC 传递。
    std::string _fdfsFileId;  // 派生测试上传样例后取得的真实 FastDFS ID。
    std::string _fileContent;  // 样例 xlsx 原始内容，仅供测试上传至 FastDFS。
    std::shared_ptr<ExcelParser> _parser;  // 无共享工作簿的实际解析器。
};

/** @brief 测试上传资源的作用域句柄，析构时只删除本测试创建的远端文件；客户端须保持可用。 */
class FastDfsFile {
public:
    /** @brief 上传给定二进制内容，失败抛出标准异常，调用方须提前初始化客户端。 */
    explicit FastDfsFile(const std::string& content);
    /** @brief 删除本对象上传的远端文件；删除失败使测试失败。 */
    ~FastDfsFile();
    FastDfsFile(const FastDfsFile&) = delete;
    FastDfsFile& operator=(const FastDfsFile&) = delete;
    /** @brief 返回真实存储 ID，仅在本句柄存活时有效。 */
    const std::string& getId() const;

private:
    std::string _fileId;  // 本对象拥有并负责删除的远端文件 ID。
};

/** @brief 为直接业务和 RPC 接口测试初始化真实 FastDFS，每个用例上传并删除自己的工作簿。 */
class FastDfsWorkbookTest : public WorkbookTest {
public:
    /** @brief 使用 FDFS_TEST_TRACKER 或默认 dev-tracker:22122 初始化 SDK。 */
    static void SetUpTestSuite();
    /** @brief 全部用例释放下载、上传资源后销毁 SDK。 */
    static void TearDownTestSuite();

protected:
    /** @brief 创建本地样例，上传样例并保存真实 ID。 */
    void SetUp() override;
    /** @brief 先删除远端样例，再删除本地样例。 */
    void TearDown() override;

private:
    std::unique_ptr<FastDfsFile> _uploadedFile;  // 本用例的远端样例，客户端销毁前释放。
};

/** @brief 返回测试 Tracker 和短超时配置，不初始化客户端。 */
FastDFSConfig fastDfsTestConfig();

/** @brief 同时断言异常类型与业务码，防止把任意标准异常误判为预期的失败。 */
void expectError(const std::function<void()>& operation, chat2Data::ErrorCode expected);

}  // namespace test
}  // namespace excelParserService
