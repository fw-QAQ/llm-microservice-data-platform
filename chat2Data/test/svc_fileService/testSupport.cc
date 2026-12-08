#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <set>
#include <stdexcept>

#include <OpenXLSX/OpenXLSX.hpp>
#include <bite_scaffold/fdfs.h>
#include <bite_scaffold/log.h>
#include <bite_scaffold/rpc.h>
#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <odb/connection.hxx>

#include "excelParserBusiness.h"
#include "excelParserServiceImpl.h"
#include "testSupport.h"
#include "userService.pb.h"
#include "utils.h"

namespace fileService {
namespace test {
namespace {

std::string environment(const char* name, const std::string& fallback) {
    const char* value = std::getenv(name);
    return value ? value : fallback;
}

void applyGeneratedSql(const std::shared_ptr<odb::database>& database, const std::string& name) {
    std::ifstream input(std::string(FILE_TEST_SQL_DIRECTORY) + "/" + name);
    if (!input) {
        throw std::runtime_error("未找到 ODB 生成的测试建表 SQL");
    }
    std::string sql((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    sql = std::regex_replace(sql, std::regex("/\\*[\\s\\S]*?\\*/"), "");
    sql = std::regex_replace(sql, std::regex("--[^\\n]*"), "");
    std::size_t start = 0;
    for (std::size_t end = sql.find(';'); end != std::string::npos; end = sql.find(';', start)) {
        const std::string statement = sql.substr(start, end - start);
        if (statement.find_first_not_of(" \t\r\n") != std::string::npos) {
            // 仅在当前进程独立 schema 中执行编译器生成的 DDL，业务程序不会自动执行 SQL。
            database->connection()->execute(statement);
        }
        start = end + 1;
    }
}

class SessionTestService : public chat2Data::userService::UserService {
public:
    explicit SessionTestService(const std::string& userId) : _userId(userId) {}

    void IsSessionValid(google::protobuf::RpcController*,
                        const chat2Data::userService::IsSessionValidRequest* request,
                        chat2Data::userService::IsSessionValidResponse* response,
                        google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        response->set_request_id(request->request_id());
        response->set_is_valid(request->session_id() == "valid-session"
                               || request->session_id() == "other-session");
        if (response->is_valid()) {
            response->set_user_id(request->session_id() == "other-session" ? "another-user" : _userId);
        }
    }

private:
    std::string _userId;  // 测试会话对应的独立用户 ID。
};

}  // namespace

biteodb::mysql_settings DataTest::_mysqlConfig;
biteredis::redis_settings DataTest::_redisConfig;
std::shared_ptr<odb::database> DataTest::_database;
std::shared_ptr<sw::redis::Redis> DataTest::_redis;
std::shared_ptr<odb::database> DataTest::_admin;
std::string DataTest::_schema;
bool DataTest::_ready = false;

void expectError(const std::function<void()>& operation, chat2Data::ErrorCode code) {
    try {
        operation();
        ADD_FAILURE() << "应抛出指定项目异常";
    } catch (const chat2Data::Chat2DataException& error) {
        EXPECT_EQ(error.getErrorCode(), code);
    }
}

void DataTest::SetUpTestSuite() {
    bitelog::log_settings logSettings;
    logSettings.level = spdlog::level::warn;
    bitelog::bitelog_init(logSettings);
    if (!std::getenv("CHAT2DATA_MYSQL_PASSWORD") || !std::getenv("CHAT2DATA_REDIS_PASSWORD")) {
        GTEST_SKIP() << "真实后端测试需要 CHAT2DATA_MYSQL_PASSWORD 和 CHAT2DATA_REDIS_PASSWORD";
    }

    _mysqlConfig.host = environment("CHAT2DATA_MYSQL_HOST", "dev-mysql");
    _mysqlConfig.port = static_cast<unsigned int>(std::stoul(environment("CHAT2DATA_MYSQL_PORT", "3306")));
    _mysqlConfig.user = environment("CHAT2DATA_MYSQL_USER", "root");
    _mysqlConfig.passwd = environment("CHAT2DATA_MYSQL_PASSWORD", "");
    _mysqlConfig.db = "mysql";
    _admin = biteodb::DBFactory::mysql(_mysqlConfig);
    _schema = "chat2data_file_test_" + chat2Data::Utils::uuid();
    _admin->connection()->execute(
        "CREATE DATABASE `" + _schema + "` CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci");
    _mysqlConfig.db = _schema;
    _database = biteodb::DBFactory::mysql(_mysqlConfig);
    applyGeneratedSql(_database, "fileInfoEntity.sql");
    applyGeneratedSql(_database, "worksheetEntity.sql");

    _redisConfig.host = environment("CHAT2DATA_REDIS_HOST", "dev-redis");
    _redisConfig.port = std::stoi(environment("CHAT2DATA_REDIS_PORT", "6379"));
    _redisConfig.user = environment("CHAT2DATA_REDIS_USER", "default");
    _redisConfig.passwd = environment("CHAT2DATA_REDIS_PASSWORD", "");
    _redisConfig.db = std::stoi(environment("CHAT2DATA_REDIS_DB", "0"));
    _redis = biteredis::RedisFactory::create(_redisConfig);
    ASSERT_EQ(_redis->ping(), "PONG");
    _ready = true;
}

void DataTest::TearDownTestSuite() {
    _database.reset();
    _redis.reset();
    if (_admin && _schema.compare(0, 20, "chat2data_file_test_") == 0) {
        EXPECT_NO_THROW(_admin->connection()->execute("DROP DATABASE `" + _schema + "`"));
    }
    _admin.reset();
    _ready = false;
}

void DataTest::SetUp() {
    if (!_ready) {
        GTEST_SKIP() << "没有可用的独立后端测试 schema";
    }
    _fileData = std::make_shared<FileData>(_database, _redis);
    _worksheetData = std::make_shared<WorksheetData>(_database, _redis);
    _channels = std::make_shared<biterpc::SvcChannels>();
    _channels->setWatch("userService");
    _channels->setWatch("ExcelParserService");
    _business = std::make_shared<FileBusiness>(_fileData, _worksheetData, _channels);
    _userId = chat2Data::Utils::uuid();
    _directory = (std::filesystem::temp_directory_path() / ("fileServiceTest_" + _userId)).string();
    std::filesystem::create_directories(_directory);
}

void DataTest::TearDown() {
    for (const auto& server : {_excelServer, _userServer}) {
        if (server) {
            server->Stop(0);
            server->Join();
        }
    }
    _excelServer.reset();
    _userServer.reset();
    std::set<std::string> remoteIds(_remoteIds.begin(), _remoteIds.end());
    for (const auto& fileId : _fileIds) {
        try {
            const auto file = _fileData->getFileInfoById(fileId);
            if (file) {
                if (!file->_fdfsFileId.empty()) {
                    remoteIds.insert(file->_fdfsFileId);
                }
                EXPECT_TRUE(_fileData->deleteFileInfoById(fileId, file->_fdfsFileId));
            }
            _fileData->deleteFileCache(fileId);
            _worksheetData->deleteWorksheetCache(fileId);
        } catch (const std::exception& error) {
            ADD_FAILURE() << "测试记录清理失败: " << error.what();
        }
    }
    if (_ownsFastDfs) {
        for (const auto& id : remoteIds) {
            EXPECT_TRUE(bitefdfs::FDFSClient::remove(id)) << "测试远端对象清理失败: " << id;
        }
        bitefdfs::FDFSClient::destroy();
    }
    if (!_directory.empty()) {
        std::error_code error;
        std::filesystem::remove_all(_directory, error);
        EXPECT_FALSE(error) << error.message();
    }
}

FileInfo DataTest::makeFile(const std::string& fileName, const std::string& extension) {
    FileInfo fileInfo;
    fileInfo._fileId = chat2Data::Utils::uuid();
    fileInfo._fileName = fileName;
    fileInfo._fileSize = 10;
    fileInfo._uploadTime = 100;
    fileInfo._fileExt = extension;
    fileInfo._userId = _userId;
    _fileIds.push_back(fileInfo._fileId);
    _fileData->saveFileInfo(fileInfo);
    return fileInfo;
}

std::string DataTest::makeWorkbook() {
    const auto path = (std::filesystem::path(_directory) / "原始数据.xlsx").string();
    OpenXLSX::XLDocument document;
    document.create(path, OpenXLSX::XLForceOverwrite);
    auto sheet = document.workbook().worksheet("Sheet1");
    sheet.setName("原始 数据");
    sheet.cell("A1").value() = "编号";
    sheet.cell("B1").value() = "说明";
    sheet.cell("A2").value() = 42;
    sheet.cell("B2").value() = "中文内容";
    document.workbook().addWorksheet("空表");
    document.save();
    document.close();
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("测试工作簿读取失败");
    }
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

void DataTest::startFastDfs() {
    bitefdfs::fdfs_settings settings;
    settings.trackers = {environment("FDFS_TEST_TRACKER", "dev-tracker:22122")};
    settings.connect_timeout = 2;
    settings.network_timeout = 3;
    bitefdfs::FDFSClient::init(settings);
    _ownsFastDfs = true;
}

void DataTest::startDependencies() {
    auto userService = std::make_unique<SessionTestService>(_userId);
    _userServer = biterpc::RpcServerFactory::create(0, userService.release());
    ASSERT_TRUE(_userServer);
    _channels->addNode("userService", "127.0.0.1:" + std::to_string(_userServer->listen_address().port));
    auto excelBusiness = std::make_shared<excelParserService::ExcelParserBusiness>(_directory + "/parser");
    auto excelService = std::make_unique<excelParserService::ExcelParserServiceImpl>(excelBusiness);
    _excelServer = biterpc::RpcServerFactory::create(0, excelService.release());
    ASSERT_TRUE(_excelServer);
    _channels->addNode("ExcelParserService", "127.0.0.1:" + std::to_string(_excelServer->listen_address().port));
}

std::string DataTest::uploadRaw(const std::string& content) {
    const auto id = bitefdfs::FDFSClient::upload_from_buff(content);
    if (!id) {
        throw std::runtime_error("测试原始文件上传失败");
    }
    _remoteIds.push_back(*id);
    return *id;
}

}  // namespace test
}  // namespace fileService
