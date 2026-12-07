#pragma once

#include <functional>
#include <memory>
#include <string>

#include <gtest/gtest.h>

#include "errorHandler.h"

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
    std::string _fdfsFileId;  // 文件服务提供的存储标识，测试不连接 FastDFS。
    std::string _fileContent;  // 样例 xlsx 的原始二进制内容，用于真实 RPC 请求。
    std::shared_ptr<ExcelParser> _parser;  // 无共享工作簿的实际解析器。
};

/** @brief 同时断言异常类型与业务码，防止把任意标准异常误判为预期的失败。 */
void expectError(const std::function<void()>& operation, chat2Data::ErrorCode expected);

}  // namespace test
}  // namespace excelParserService
