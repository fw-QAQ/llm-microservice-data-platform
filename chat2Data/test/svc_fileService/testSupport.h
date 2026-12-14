#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <bite_scaffold/odb.h>
#include <bite_scaffold/redis.h>
#include <gtest/gtest.h>

#include "errorHandler.h"
#include "fileBusiness.h"
#include "fileData.h"
#include "worksheetData.h"

namespace databaseService { class DBBusiness; }

namespace brpc { class Server; }
namespace biterpc { class SvcChannels; }

namespace fileService {
namespace test {

/** @brief 断言具体项目异常及错误码，不能以任意标准异常作为通过依据。 */
void expectError(const std::function<void()>& operation, chat2Data::ErrorCode code);

// 每个测试进程创建独立 schema，只清理本进程记录、缓存和远端对象，不操作业务库。
class DataTest : public testing::Test {
public:
    /** @brief 从环境读取认证配置，在独立测试 schema 中执行 ODB 生成 SQL。 */
    static void SetUpTestSuite();
    /** @brief 仅删除带固定前缀的本进程测试 schema。 */
    static void TearDownTestSuite();

protected:
    /** @brief 准备独立用户、数据对象和临时目录；没有认证配置时明确跳过后端测试。 */
    void SetUp() override;
    /** @brief 等待测试 RPC 停止，清理本用例文件、缓存、远端对象及临时目录。 */
    void TearDown() override;
    /** @brief 保存一个仅含元数据的测试文件，并登记清理。 */
    FileInfo makeFile(const std::string& fileName = "数据.xlsx", const std::string& extension = ".xlsx");
    /** @brief 生成含中文、数字和空表的真实工作簿，返回原始二进制内容。 */
    std::string makeWorkbook();
    /** @brief 初始化当前测试进程 FastDFS；与 FileServerBuilder 的初始化不同时使用。 */
    void startFastDfs();
    /** @brief 启动真实 Excel RPC 和只实现会话校验的用户测试 RPC，加入当前业务的信道管理器。 */
    void startDependencies();
    /** @brief 测试直接上传的远端对象会被登记，仅清理当前用例对象。 */
    std::string uploadRaw(const std::string& content);

    static biteodb::mysql_settings _mysqlConfig;  // 数据库名为本进程生成的测试 schema。
    static biteredis::redis_settings _redisConfig;  // 外部认证配置，不在测试输出中打印。
    static std::shared_ptr<odb::database> _database;  // 本进程独立测试 schema 的连接池。
    static std::shared_ptr<sw::redis::Redis> _redis;  // 仅操作本用例业务 ID 对应缓存键。
    std::shared_ptr<FileData> _fileData;  // 实际 ODB/Redis 数据对象。
    std::shared_ptr<WorksheetData> _worksheetData;  // 实际映射数据对象。
    std::shared_ptr<biterpc::SvcChannels> _channels;  // 测试节点信道。
    std::shared_ptr<FileBusiness> _business;  // 被测业务。
    std::string _userId;  // 本用例的独立业务用户 ID。
    std::string _directory;  // 本用例独立临时目录。
    std::vector<std::string> _fileIds;  // 本用例创建或污染缓存的文件 ID。
    std::vector<std::string> _remoteIds;  // 本用例通过 SDK 直接上传的远端对象。

private:
    static bool _ready;  // 认证配置及独立 schema 是否准备成功。
    static std::string _schema;  // 只允许删除 chat2data_file_test_ 前缀的自建 schema。
    static std::shared_ptr<odb::database> _admin;  // 仅创建、删除自建测试 schema。
    std::shared_ptr<brpc::Server> _excelServer;  // 当前进程中的真实 Excel 解析 RPC。
    std::shared_ptr<brpc::Server> _userServer;  // 当前进程中的会话测试 RPC。
    std::shared_ptr<brpc::Server> _dbServer;  // 使用真实 SQLite 内存驱动的数据库 RPC。
    std::shared_ptr<databaseService::DBBusiness> _dbBusiness;  // 在 RPC 停止后回收动态表。
    bool _ownsFastDfs = false;  // 本用例是否负责释放 SDK 全局资源。
};

}  // namespace test
}  // namespace fileService
