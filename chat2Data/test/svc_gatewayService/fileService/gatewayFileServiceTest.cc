#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <bite_scaffold/etcd.h>
#include <bite_scaffold/json_util.h>
#include <bite_scaffold/log.h>
#include <bite_scaffold/rpc.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>
#include <httplib.h>
#include <spdlog/sinks/ostream_sink.h>

#include "aiService.pb.h"
#include "errorHandler.h"
#include "fileService.pb.h"
#include "gatewayServiceImpl.h"
#include "userService.pb.h"

namespace GatewayService {
namespace {

namespace aiRpc = chat2Data::AiService;
namespace fileRpc = chat2Data::fileService;
namespace userRpc = chat2Data::userService;
using chat2Data::ErrorCode;

struct FileApi {
    const char* path;  // 对外 HTTP 路径。
    const char* verb;  // HTTP 方法。
    const char* method;  // 对应的文件 RPC 方法。
    bool jsonBody;  // 是否从 JSON 正文读取参数，其余入口读取查询和路径参数。
};

static const std::vector<FileApi> APIS = {
    {"/api/file/upload/info", "POST", "UploadFileInfo", true},
    {"/api/file/info", "GET", "GetFileInfo", false},
    {"/api/file/upload", "POST", "UploadFile", false},
    {"/api/file/download", "GET", "DownloadFile", false},
    {"/api/file/file-id", "DELETE", "DeleteFile", false},
    {"/api/file/preview", "POST", "PreviewExcel", true},
    {"/api/file/list", "POST", "GetFileList", true},
    {"/api/file/chat/map", "POST", "HandleFileChatSessionMap", true},
    {"/api/file/sqlite/upload", "POST", "UploadSQLiteFile", false},
    {"/api/file/sqlite/info", "GET", "GetSQLiteFile", false},
    {"/api/file/worksheet/tables", "GET", "GetWorksheetDBTables", false},
};

// 同时包含 NUL、非 UTF-8 字节和换行，不能按 C 字符串或 JSON 处理。
static const std::string CONTENT("PK\0\xff\r\nfile-data", 15);

class RecordingAuthService : public userRpc::UserService {
public:
    enum class Behavior { SUCCESS, INVALID_SESSION, EMPTY_USER, TRANSPORT_ERROR, BUSINESS_ERROR };

    void setBehavior(Behavior behavior) {
        std::lock_guard<std::mutex> lock(_mutex);
        _behavior = behavior;
    }

    std::vector<userRpc::IsSessionValidRequest> calls() const {
        std::lock_guard<std::mutex> lock(_mutex);
        return _calls;
    }

    void IsSessionValid(google::protobuf::RpcController* controller,
                        const userRpc::IsSessionValidRequest* request,
                        userRpc::IsSessionValidResponse* response, google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        std::lock_guard<std::mutex> lock(_mutex);
        _calls.push_back(*request);
        response->set_request_id(request->request_id());
        if (_behavior == Behavior::TRANSPORT_ERROR) {
            controller->SetFailed("simulated auth transport error");
            return;
        }
        if (_behavior == Behavior::BUSINESS_ERROR) {
            response->set_error_code(static_cast<int>(ErrorCode::USER_REDIS_ERROR));
            response->set_error_msg("用户缓存不可用");
            return;
        }
        response->set_is_valid(_behavior != Behavior::INVALID_SESSION);
        if (_behavior != Behavior::EMPTY_USER) {
            response->set_user_id("trusted-user");
        }
    }

private:
    mutable std::mutex _mutex;  // 保护行为配置及跨 HTTP/RPC 线程的请求记录。
    Behavior _behavior = Behavior::SUCCESS;  // 当前鉴权返回方式。
    std::vector<userRpc::IsSessionValidRequest> _calls;  // 收到的真实协议请求。
};

class RecordingFileService : public fileRpc::FileService {
public:
    enum class Behavior { SUCCESS, TRANSPORT_ERROR, BUSINESS_ERROR, EMPTY_RESULT, EMPTY_ARRAYS, BAD_FILENAME, SQLITE };
    struct Call {
        std::string method;  // 收到的 RPC 名称。
        std::string body;  // 序列化的请求协议。
        std::string attachment;  // 原始请求附件。
    };

    void setBehavior(const std::string& method, Behavior behavior) {
        std::lock_guard<std::mutex> lock(_mutex);
        _method = method;
        _behavior = behavior;
    }

    std::vector<Call> calls() const {
        std::lock_guard<std::mutex> lock(_mutex);
        return _calls;
    }

    void CallMethod(const google::protobuf::MethodDescriptor* method, google::protobuf::RpcController* controller,
                    const google::protobuf::Message* request, google::protobuf::Message* response,
                    google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        std::lock_guard<std::mutex> lock(_mutex);
        auto& brpcController = *static_cast<brpc::Controller*>(controller);
        _calls.push_back({method->name(), request->SerializeAsString(),
                          brpcController.request_attachment().to_string()});
        const Behavior behavior = method->name() == _method ? _behavior : Behavior::SUCCESS;
        if (behavior == Behavior::TRANSPORT_ERROR) {
            controller->SetFailed("simulated file transport error");
            return;
        }
        // 故意使用不同后端请求 ID，验证 HTTP 响应始终对应入口请求。
        const auto* reflection = response->GetReflection();
        const auto* descriptor = response->GetDescriptor();
        reflection->SetString(response, descriptor->FindFieldByName("request_id"), "backend-request");
        if (behavior == Behavior::BUSINESS_ERROR) {
            reflection->SetInt32(response, descriptor->FindFieldByName("error_code"),
                                 static_cast<int>(ErrorCode::FILE_DEPENDENCY_NOT_READY));
            reflection->SetString(response, descriptor->FindFieldByName("error_msg"), "文件依赖尚未就绪");
            // 失败响应即使携带附件，网关也不能把它作为文件发送。
            brpcController.response_attachment().append("unexpected attachment");
            return;
        }
        if (behavior == Behavior::EMPTY_RESULT) {
            return;
        }
        if (method->name() == "UploadFileInfo") {
            static_cast<fileRpc::UploadFileInfoResponse*>(response)->mutable_result()->set_file_id("generated-file");
        } else if (method->name() == "GetFileInfo") {
            auto& info = *static_cast<fileRpc::GetFileInfoResponse*>(response)->mutable_result();
            info.set_file_id("file-id");
            info.set_file_name(behavior == Behavior::BAD_FILENAME ? "bad\r\nInjected: yes" : "员工\"薪资.xlsx");
            info.set_file_size(5000000000LL);
            info.set_upload_time(6000000000LL);
            info.set_file_ext(behavior == Behavior::SQLITE ? ".db" : ".xlsx");
        } else if (method->name() == "DownloadFile") {
            brpcController.response_attachment().append(CONTENT);
        } else if (method->name() == "PreviewExcel") {
            auto& preview = *static_cast<fileRpc::PreviewExcelResponse*>(response)->mutable_result();
            preview.set_file_id("file-id");
            preview.set_file_name("员工.xlsx");
            preview.set_file_size(5000000000LL);
            preview.set_file_ext(".xlsx");
            auto& excel = *preview.mutable_excel_data();
            if (behavior != Behavior::EMPTY_ARRAYS) {
                auto& sheet = *excel.add_sheets();
                sheet.set_name("员工表");
                sheet.set_total_rows(101);
                sheet.set_col_count(2);
                sheet.set_current_page(2);
                sheet.set_total_pages(3);
                sheet.set_page_size(50);
                sheet.add_columns("姓名");
                sheet.add_columns("工资");
                auto& row = *sheet.add_data();
                row.add_cells("张三");
                row.add_cells("1.50");
                excel.add_sheets()->set_name("空表");
            }
        } else if (method->name() == "GetFileList") {
            auto& result = *static_cast<fileRpc::GetFileListResponse*>(response)->mutable_result();
            if (behavior != Behavior::EMPTY_ARRAYS) {
                auto& file = *result.add_file_list();
                file.set_file_id("file-id");
                file.set_file_name("员工.xlsx");
                file.set_file_size(5000000000LL);
                file.set_upload_time(6000000000LL);
                file.set_chat_session_id("chat-id");
            }
        } else if (method->name() == "UploadSQLiteFile") {
            static_cast<fileRpc::UploadSQLiteFileResponse*>(response)->mutable_result()->set_file_id("sqlite-file");
        } else if (method->name() == "GetSQLiteFile") {
            static_cast<fileRpc::GetSQLiteFileResponse*>(response)->mutable_result()->set_fdfsfileid("group1/test.db");
        } else if (method->name() == "GetWorksheetDBTables") {
            auto& result = *static_cast<fileRpc::GetWorksheetDBTablesResponse*>(response)->mutable_result();
            if (behavior != Behavior::EMPTY_ARRAYS) {
                result.add_worksheet_dbtables("table_员工");
                result.add_worksheet_dbtables("table_2");
            }
        }
    }

private:
    mutable std::mutex _mutex;  // 保护模拟行为与真实 RPC 线程的记录。
    std::string _method;  // 本次需要改变返回行为的 RPC，其他方法成功。
    Behavior _behavior = Behavior::SUCCESS;  // 指定方法的响应方式。
    std::vector<Call> _calls;  // 已收到的请求及原始附件。
};

// 记录 AI 请求及其到达时已经发生的文件 RPC 次数，验证网关按顺序调用两个服务。
class RecordingAIService : public aiRpc::AIService {
public:
    struct Call {
        aiRpc::UpdateSessionFileRequest request;  // 收到的会话绑定参数。
        std::size_t fileCalls;  // 此时已完成的文件服务请求数。
    };

    /** @brief 借用同一测试夹具中的文件服务，生命周期覆盖所有 RPC。 */
    explicit RecordingAIService(const RecordingFileService& files) : _files(files) {}

    /** @brief 返回已记录的绑定请求副本，避免测试线程读取仍在修改的记录。 */
    std::vector<Call> calls() const {
        std::lock_guard<std::mutex> lock(_mutex);
        return _calls;
    }

    /** @brief 用指定的聊天 ID 模拟业务拒绝和通信失败，其他请求返回成功。 */
    void UpdateSessionFile(google::protobuf::RpcController* controller,
                           const aiRpc::UpdateSessionFileRequest* request,
                           aiRpc::UpdateSessionFileResponse* response, google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        std::lock_guard<std::mutex> lock(_mutex);
        _calls.push_back({*request, _files.calls().size()});
        response->set_request_id(request->request_id());
        if (request->chat_session_id() == "denied") {
            response->set_error_code(static_cast<int>(ErrorCode::AI_ACCESS_DENIED));
        } else if (request->chat_session_id() == "offline") {
            controller->SetFailed("AI 服务通信失败");
        }
    }

private:
    const RecordingFileService& _files;  // 读取已经发生的文件调用。
    mutable std::mutex _mutex;  // 同步 RPC 线程与测试线程。
    std::vector<Call> _calls;  // 每次绑定的记录。
};

class GatewayFileServiceTest : public testing::TestWithParam<FileApi> {
protected:
    void SetUp() override {
        bitelog::g_logger = std::make_shared<spdlog::logger>(
            "gatewayFileServiceTest", std::make_shared<spdlog::sinks::ostream_sink_mt>(_logs));
        bitelog::g_logger->set_level(spdlog::level::info);
        ASSERT_EQ(_rpcServer.AddService(&_auth, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(_rpcServer.AddService(&_files, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(_rpcServer.AddService(&_ai, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        brpc::ServerOptions options;
        options.num_threads = 4;
        ASSERT_EQ(_rpcServer.Start("127.0.0.1:0", &options), 0);
        _rpcAddress = "127.0.0.1:" + std::to_string(_rpcServer.listen_address().port);
        _channels = std::make_shared<biterpc::SvcChannels>();
        // 自定义三个服务名称，验证配置能到达接口层，不依赖默认名称。
        for (const char* service : {"testUser", "testFile", "testAI"}) {
            _channels->setWatch(service);
            _channels->addNode(service, _rpcAddress);
        }
        auto callback = [](std::string, std::string) {};
        _watcher = std::make_shared<bitesvc::SvcWatcher>("http://127.0.0.1:1", callback, callback);
        _impl = std::make_unique<GatewayServiceImpl>(
            _channels, _watcher, "testUser", "testFile", "DataBaseService", "testAI");
        _impl->bindRoutes(_httpServer);
        _httpServer.new_task_queue = [] { return new httplib::ThreadPool(2); };
        const int port = _httpServer.bind_to_any_port("127.0.0.1");
        ASSERT_GT(port, 0);
        _httpThread = std::thread([this] { _httpServer.listen_after_bind(); });
        _httpServer.wait_until_ready();
        _client = std::make_unique<httplib::Client>("127.0.0.1", port);
        _client->set_connection_timeout(1, 0);
        _client->set_read_timeout(3, 0);
        _request["requestId"] = "gateway-request";
        _request["sessionId"] = "private-session";
        _request["fileId"] = "file-id";
        _request["filename"] = "数据 +&.db";
        _request["chatSessionId"] = "chat-id";
        _request["userId"] = "forged-user";
        _request["fileInfo"]["filename"] = "员工.xlsx";
        _request["fileInfo"]["fileSize"] = static_cast<Json::Int64>(5000000000LL);
        _request["fileInfo"]["fileExt"] = "xlsx";
    }

    void TearDown() override {
        _httpServer.stop();
        if (_httpThread.joinable()) {
            _httpThread.join();
        }
        _rpcServer.Stop(0);
        _rpcServer.Join();
        // sink 借用本用例的日志流，先换回全局默认日志器，再析构该流。
        bitelog::g_logger = spdlog::default_logger();
    }

    httplib::Result send(bool duplicateSession = false) {
        const auto& api = GetParam();
        if (api.jsonBody) {
            std::string body;
            if (!bitejson::serialize(_request, &body)) {
                throw std::runtime_error("测试 JSON 序列化失败");
            }
            return _client->Post(api.path, body, "application/json");
        }
        httplib::Params query;
        for (const char* field : {"requestId", "sessionId"}) {
            if (_request.isMember(field)) {
                query.emplace(field, _request[field].asString());
            }
        }
        if (duplicateSession) {
            query.emplace("sessionId", "second-session");
        }
        const std::string method = api.method;
        const char* field = method == "UploadSQLiteFile" ? "filename" : "fileId";
        if (method != "DeleteFile" && _request.isMember(field)) {
            query.emplace(field, _request[field].asString());
        }
        const auto path = httplib::append_query_params(api.path, query);
        if (std::string(api.verb) == "GET") {
            return _client->Get(path);
        }
        if (std::string(api.verb) == "DELETE") {
            return _client->Delete(path);
        }
        return _client->Post(path, CONTENT, "application/octet-stream");
    }

    Json::Value expectJson(const httplib::Result& response, int status, int code) {
        EXPECT_TRUE(response);
        if (!response) {
            return Json::Value();
        }
        EXPECT_EQ(response->status, status);
        EXPECT_NE(response->get_header_value("Content-Type").find("application/json"), std::string::npos);
        Json::Value body;
        std::string error;
        EXPECT_TRUE(bitejson::unserialize(response->body, &body, &error));
        EXPECT_EQ(body["requestId"].asString(), "gateway-request");
        EXPECT_EQ(body["errorCode"].asInt(), code);
        return body;
    }

    RecordingAuthService _auth;  // 独立用户测试服务，只处理真实鉴权 RPC。
    RecordingFileService _files;  // 记录并模拟十一项文件 RPC，无数据库或 FastDFS 依赖。
    RecordingAIService _ai{_files};  // 模拟 AI 绑定结果。
    brpc::Server _rpcServer;  // 同时承载三类测试服务的真实 brpc 监听。
    std::ostringstream _logs;  // 检查敏感会话和附件没有进入日志。
    std::string _rpcAddress;  // 本用例的服务地址。
    std::shared_ptr<biterpc::SvcChannels> _channels;  // 脚手架信道管理器。
    std::shared_ptr<bitesvc::SvcWatcher> _watcher;  // 未启动的发现对象，不访问 Etcd。
    std::unique_ptr<GatewayServiceImpl> _impl;  // 真实接口实例，所有 HTTP 请求均经过路由。
    httplib::Server _httpServer;  // 本机 HTTP 测试服务器。
    std::thread _httpThread;  // 监听线程，在组件析构前回收。
    std::unique_ptr<httplib::Client> _client;  // 请求真实 HTTP 端口。
    Json::Value _request;  // 测试请求的字段。
};

// 按协议能力选择用例参数，避免在不适用的接口上生成空测试。
class GatewayFileResultTest : public GatewayFileServiceTest {};
class GatewayFileCollectionsTest : public GatewayFileServiceTest {};
class GatewayFileIntegerTest : public GatewayFileServiceTest {};
class GatewayFilePreviewTest : public GatewayFileServiceTest {};
class GatewayFileDownloadTest : public GatewayFileServiceTest {};

TEST_P(GatewayFileServiceTest, ForwardsExactFieldsAndDocumentedResults) {
    const auto response = send();
    const std::string method = GetParam().method;
    ASSERT_TRUE(response);
    if (method == "DownloadFile") {
        EXPECT_EQ(response->status, 200);
        EXPECT_EQ(response->body, CONTENT);
        EXPECT_EQ(response->get_header_value("Content-Type"), "application/octet-stream");
        EXPECT_EQ(response->get_header_value("Content-Disposition"), "attachment; filename=\"员工\\\"薪资.xlsx\"");
    } else {
        const auto body = expectJson(response, 200, 0);
        const auto& result = body["result"];
        EXPECT_EQ(body["errorMsg"].asString(), method == "DeleteFile" ? "删除成功" : "");
        if (method == "UploadFileInfo") {
            EXPECT_EQ(result["fileId"].asString(), "generated-file");
        } else if (method == "UploadFile") {
            EXPECT_EQ(result["fileId"].asString(), "file-id");
        } else if (method == "UploadSQLiteFile") {
            EXPECT_EQ(result["fileId"].asString(), "sqlite-file");
        } else if (method == "GetFileInfo") {
            EXPECT_EQ(result["fileName"].asString(), "员工\"薪资.xlsx");
            EXPECT_EQ(result["fileSize"].asInt64(), 5000000000LL);
            EXPECT_EQ(result["uploadTime"].asInt64(), 6000000000LL);
            EXPECT_EQ(result["fileExt"].asString(), ".xlsx");
        } else if (method == "PreviewExcel") {
            const auto& sheets = result["excelData"]["sheets"];
            ASSERT_EQ(sheets.size(), 2U);
            EXPECT_EQ(result["fileSize"].asInt64(), 5000000000LL);
            EXPECT_EQ(sheets[0]["name"].asString(), "员工表");
            EXPECT_EQ(sheets[0]["totalRows"].asInt(), 101);
            EXPECT_EQ(sheets[0]["colCount"].asInt(), 2);
            EXPECT_EQ(sheets[0]["currentPage"].asInt(), 2);
            EXPECT_EQ(sheets[0]["totalPages"].asInt(), 3);
            EXPECT_EQ(sheets[0]["pageSize"].asInt(), 50);
            EXPECT_EQ(sheets[0]["columns"][0].asString(), "姓名");
            EXPECT_EQ(sheets[0]["data"][0][1].asString(), "1.50");
            EXPECT_TRUE(sheets[1]["columns"].isArray());
            EXPECT_TRUE(sheets[1]["data"].isArray());
            EXPECT_TRUE(sheets[1]["data"].empty());
        } else if (method == "GetFileList") {
            ASSERT_EQ(result["fileList"].size(), 1U);
            EXPECT_EQ(result["fileList"][0]["fileSize"].asInt64(), 5000000000LL);
            EXPECT_EQ(result["fileList"][0]["uploadTime"].asInt64(), 6000000000LL);
            EXPECT_EQ(result["fileList"][0]["chatSessionId"].asString(), "chat-id");
        } else if (method == "GetSQLiteFile") {
            EXPECT_EQ(result["fdfsFileId"].asString(), "group1/test.db");
        } else if (method == "GetWorksheetDBTables") {
            ASSERT_EQ(result["worksheetDbTables"].size(), 2U);
            EXPECT_EQ(result["worksheetDbTables"][0].asString(), "table_员工");
        }
    }
    const auto authCalls = _auth.calls();
    ASSERT_EQ(authCalls.size(), 1U);
    EXPECT_EQ(authCalls[0].request_id(), "gateway-request");
    EXPECT_EQ(authCalls[0].session_id(), "private-session");
    const auto calls = _files.calls();
    ASSERT_EQ(calls.size(), method == "DownloadFile" || method == "HandleFileChatSessionMap" ? 2U : 1U);
    if (method == "HandleFileChatSessionMap") {
        const std::vector<RecordingAIService::Call> bindings = _ai.calls();
        ASSERT_EQ(bindings.size(), 1U);
        EXPECT_EQ(calls.front().method, "GetFileInfo");
        EXPECT_EQ(bindings.front().fileCalls, 1U);
        EXPECT_EQ(bindings.front().request.user_id(), "trusted-user");
        EXPECT_EQ(bindings.front().request.request_id(), "gateway-request");
        EXPECT_EQ(bindings.front().request.file_id(), "file-id");
        EXPECT_EQ(bindings.front().request.chat_session_id(), "chat-id");
    }
    EXPECT_EQ(calls.back().method, method);
    for (const auto& call : calls) {
        const auto* descriptor = fileRpc::FileService::descriptor()->FindMethodByName(call.method);
        std::unique_ptr<google::protobuf::Message> request(_files.GetRequestPrototype(descriptor).New());
        ASSERT_TRUE(request->ParseFromString(call.body));
        const auto* fields = request->GetDescriptor();
        const auto* reflection = request->GetReflection();
        EXPECT_EQ(reflection->GetString(*request, fields->FindFieldByName("request_id")), "gateway-request");
        EXPECT_EQ(reflection->GetString(*request, fields->FindFieldByName("session_id")), "private-session");
        if (fields->FindFieldByName("user_id")) {
            EXPECT_EQ(reflection->GetString(*request, fields->FindFieldByName("user_id")), "trusted-user");
        }
        if (fields->FindFieldByName("file_id")) {
            EXPECT_EQ(reflection->GetString(*request, fields->FindFieldByName("file_id")), "file-id");
        }
        if (call.method == "UploadFileInfo") {
            const auto& info = static_cast<fileRpc::UploadFileInfoRequest&>(*request).file_info();
            EXPECT_EQ(info.filename(), "员工.xlsx");
            EXPECT_EQ(info.file_size(), 5000000000LL);
            EXPECT_EQ(info.file_ext(), "xlsx");
        } else if (call.method == "UploadSQLiteFile") {
            EXPECT_EQ(static_cast<fileRpc::UploadSQLiteFileRequest&>(*request).filename(), "数据 +&.db");
        } else if (call.method == "HandleFileChatSessionMap") {
            EXPECT_EQ(static_cast<fileRpc::HandleFileChatSessionMapRequest&>(*request).chat_session_id(), "chat-id");
        } else if (call.method == "PreviewExcel") {
            EXPECT_EQ(static_cast<fileRpc::PreviewExcelRequest&>(*request).page_number(), 1);
            EXPECT_EQ(static_cast<fileRpc::PreviewExcelRequest&>(*request).page_size(), 50);
        }
        EXPECT_EQ(call.attachment, call.method == "UploadFile" || call.method == "UploadSQLiteFile" ? CONTENT : "");
    }
    EXPECT_EQ(_logs.str().find("private-session"), std::string::npos);
    EXPECT_EQ(_logs.str().find("file-data"), std::string::npos);
}

TEST_P(GatewayFileServiceTest, InvalidSessionStopsBeforeFileRpc) {
    _auth.setBehavior(RecordingAuthService::Behavior::INVALID_SESSION);
    expectJson(send(), 401, static_cast<int>(ErrorCode::USER_SESSION_INVALID));
    EXPECT_TRUE(_ai.calls().empty());
    EXPECT_TRUE(_files.calls().empty());
}

TEST_P(GatewayFileServiceTest, AuthBackendFailureIsNotInvalidSession) {
    _auth.setBehavior(RecordingAuthService::Behavior::BUSINESS_ERROR);
    const auto body = expectJson(send(), 200, static_cast<int>(ErrorCode::USER_REDIS_ERROR));
    EXPECT_EQ(body["errorMsg"].asString(), "用户缓存不可用");
    EXPECT_TRUE(_files.calls().empty());
}

TEST_P(GatewayFileServiceTest, MissingAuthIdentityStopsBeforeFileRpc) {
    _auth.setBehavior(RecordingAuthService::Behavior::EMPTY_USER);
    expectJson(send(), 500, 500);
    EXPECT_TRUE(_files.calls().empty());
}

TEST_P(GatewayFileServiceTest, AuthTransportFailureStopsBeforeFileRpc) {
    _auth.setBehavior(RecordingAuthService::Behavior::TRANSPORT_ERROR);
    expectJson(send(), 503, 503);
    EXPECT_TRUE(_files.calls().empty());
}

TEST_P(GatewayFileServiceTest, MissingUserNodeStopsBeforeFileRpc) {
    _channels->delNode("testUser", _rpcAddress);
    expectJson(send(), 503, 503);
    EXPECT_TRUE(_auth.calls().empty());
    EXPECT_TRUE(_files.calls().empty());
}

TEST_P(GatewayFileServiceTest, MissingFileNodeReturnsUnavailable) {
    _channels->delNode("testFile", _rpcAddress);
    expectJson(send(), 503, 503);
    EXPECT_EQ(_auth.calls().size(), 1U);
    EXPECT_TRUE(_files.calls().empty());
}

TEST_P(GatewayFileServiceTest, FileTransportFailureReturnsJson) {
    _files.setBehavior(GetParam().method, RecordingFileService::Behavior::TRANSPORT_ERROR);
    expectJson(send(), 503, 503);
    const std::string method = GetParam().method;
    EXPECT_EQ(_files.calls().size(), method == "DownloadFile" || method == "HandleFileChatSessionMap" ? 2U : 1U);
}

TEST_P(GatewayFileServiceTest, FileBusinessErrorPreservesCodeAndOmitsResult) {
    _files.setBehavior(GetParam().method, RecordingFileService::Behavior::BUSINESS_ERROR);
    const auto response = send();
    ASSERT_TRUE(response);
    const auto body = expectJson(response, 200, static_cast<int>(ErrorCode::FILE_DEPENDENCY_NOT_READY));
    EXPECT_EQ(body["errorMsg"].asString(), "文件依赖尚未就绪");
    EXPECT_FALSE(body.isMember("result"));
    EXPECT_FALSE(response->has_header("Content-Disposition"));
}

TEST_P(GatewayFileServiceTest, MissingSessionFieldNeverCallsBackends) {
    _request.removeMember("sessionId");
    expectJson(send(), 400, 400);
    EXPECT_TRUE(_auth.calls().empty());
    EXPECT_TRUE(_files.calls().empty());
}

TEST_P(GatewayFileResultTest, MissingSuccessResultIsRejected) {
    const std::string method = GetParam().method;
    _files.setBehavior(method, RecordingFileService::Behavior::EMPTY_RESULT);
    expectJson(send(), 500, 500);
}

TEST_P(GatewayFileCollectionsTest, EmptyCollectionsRemainJsonArrays) {
    const std::string method = GetParam().method;
    _files.setBehavior(method, RecordingFileService::Behavior::EMPTY_ARRAYS);
    const auto body = expectJson(send(), 200, 0);
    Json::Value values;
    if (method == "PreviewExcel") {
        values = body["result"]["excelData"]["sheets"];
    } else {
        values = body["result"][method == "GetFileList" ? "fileList" : "worksheetDbTables"];
    }
    EXPECT_TRUE(values.isArray());
    EXPECT_TRUE(values.empty());
}

TEST_P(GatewayFileServiceTest, RejectsMalformedJsonAndDuplicateQuery) {
    if (GetParam().jsonBody) {
        const auto response = _client->Post(GetParam().path, "{broken", "application/json");
        ASSERT_TRUE(response);
        EXPECT_EQ(response->status, 400);
    } else {
        expectJson(send(true), 400, 400);
    }
    EXPECT_TRUE(_auth.calls().empty());
    EXPECT_TRUE(_files.calls().empty());
}

TEST_P(GatewayFileIntegerTest, RejectsInvalidIntegerFieldsBeforeAuth) {
    const std::string method = GetParam().method;
    if (method == "UploadFileInfo") {
        _request["fileInfo"]["fileSize"] = static_cast<Json::UInt64>(9223372036854775808ULL);
        expectJson(send(), 400, 400);
        _request["fileInfo"]["fileSize"] = 1.5;
        expectJson(send(), 400, 400);
        _request["fileInfo"] = Json::arrayValue;
        expectJson(send(), 400, 400);
    } else if (method == "PreviewExcel") {
        for (const auto& value : {Json::Value("1"), Json::Value(1.5), Json::Value(Json::Int64(2147483648LL)),
                                  Json::Value()}) {
            _request["pageNumber"] = value;
            expectJson(send(), 400, 400);
        }
    }
    EXPECT_TRUE(_auth.calls().empty());
    EXPECT_TRUE(_files.calls().empty());
}

TEST_P(GatewayFilePreviewTest, ForwardsExplicitPagination) {
    _request["pageNumber"] = 3;
    _request["pageSize"] = 25;
    expectJson(send(), 200, 0);
    const auto calls = _files.calls();
    ASSERT_EQ(calls.size(), 1U);
    fileRpc::PreviewExcelRequest request;
    ASSERT_TRUE(request.ParseFromString(calls[0].body));
    EXPECT_EQ(request.page_number(), 3);
    EXPECT_EQ(request.page_size(), 25);
}

TEST_P(GatewayFileDownloadTest, DownloadRejectsInvalidMetadataBeforeAttachmentRpc) {
    _files.setBehavior("GetFileInfo", RecordingFileService::Behavior::BAD_FILENAME);
    expectJson(send(), 500, 500);
    const auto calls = _files.calls();
    ASSERT_EQ(calls.size(), 1U);
    EXPECT_EQ(calls[0].method, "GetFileInfo");
}

class GatewayFileMapTest : public GatewayFileServiceTest {};

// 文件检查失败或没有返回目标文件时，禁止写会话表。
TEST_P(GatewayFileMapTest, FileCheckStopsBinding) {
    //1.文件服务拒绝访问时保留错误码。
    _files.setBehavior("GetFileInfo", RecordingFileService::Behavior::BUSINESS_ERROR);
    expectJson(send(), 200, static_cast<int>(ErrorCode::FILE_DEPENDENCY_NOT_READY));

    //2.即使返回成功，缺失详情也不能继续绑定。
    _files.setBehavior("GetFileInfo", RecordingFileService::Behavior::EMPTY_RESULT);
    expectJson(send(), 500, 500);
    EXPECT_TRUE(_ai.calls().empty());
    EXPECT_EQ(_files.calls().size(), 2U);
}

// AI 拒绝、通信失败或缺少节点时，只允许读取文件。
TEST_P(GatewayFileMapTest, FailedBindingStopsShortcut) {
    //1.分别触发两种 RPC 错误和节点下线。
    _request["chatSessionId"] = "denied";
    expectJson(send(), 200, static_cast<int>(ErrorCode::AI_ACCESS_DENIED));
    _request["chatSessionId"] = "offline";
    expectJson(send(), 503, 503);
    _channels->delNode("testAI", _rpcAddress);
    expectJson(send(), 503, 503);

    //2.每次请求都在更新文件之前停止。
    EXPECT_EQ(_ai.calls().size(), 2U);
    ASSERT_EQ(_files.calls().size(), 3U);
    for (const RecordingFileService::Call& call : _files.calls()) {
        EXPECT_EQ(call.method, "GetFileInfo");
    }
}

// 第二次写入失败时先返回错误，原请求重试成功后才报告完成。
TEST_P(GatewayFileMapTest, RetryAfterShortcutFailure) {
    //1.只让最后一个 RPC 失败。
    _files.setBehavior("HandleFileChatSessionMap", RecordingFileService::Behavior::BUSINESS_ERROR);
    expectJson(send(), 200, static_cast<int>(ErrorCode::FILE_DEPENDENCY_NOT_READY));
    ASSERT_EQ(_ai.calls().size(), 1U);

    //2.恢复文件写入，确认网关转发相同的业务参数。
    _files.setBehavior("HandleFileChatSessionMap", RecordingFileService::Behavior::SUCCESS);
    expectJson(send(), 200, 0);
    const std::vector<RecordingAIService::Call> calls = _ai.calls();
    ASSERT_EQ(calls.size(), 2U);
    EXPECT_EQ(calls[0].request.SerializeAsString(), calls[1].request.SerializeAsString());
    EXPECT_EQ(_files.calls().size(), 4U);
}

// SQLite 会话只确认主关联，文件服务只收到一次查询。
TEST_P(GatewayFileMapTest, SqliteSkipsShortcut) {
    //1.模拟数据库文件并提交绑定。
    _files.setBehavior("GetFileInfo", RecordingFileService::Behavior::SQLITE);
    expectJson(send(), 200, 0);

    //2.确认没有写入 Excel 入口。
    EXPECT_EQ(_ai.calls().size(), 1U);
    ASSERT_EQ(_files.calls().size(), 1U);
    EXPECT_EQ(_files.calls().front().method, "GetFileInfo");
}

INSTANTIATE_TEST_SUITE_P(MapApi, GatewayFileMapTest, testing::Values(APIS[7]));
INSTANTIATE_TEST_SUITE_P(FileApis, GatewayFileServiceTest, testing::ValuesIn(APIS),
                        [](const testing::TestParamInfo<FileApi>& info) { return info.param.method; });
INSTANTIATE_TEST_SUITE_P(ResultApis, GatewayFileResultTest,
                        testing::Values(APIS[0], APIS[1], APIS[5], APIS[6], APIS[8], APIS[9], APIS[10]));
INSTANTIATE_TEST_SUITE_P(CollectionApis, GatewayFileCollectionsTest,
                        testing::Values(APIS[5], APIS[6], APIS[10]));
INSTANTIATE_TEST_SUITE_P(IntegerApis, GatewayFileIntegerTest, testing::Values(APIS[0], APIS[5]));
INSTANTIATE_TEST_SUITE_P(PreviewApi, GatewayFilePreviewTest, testing::Values(APIS[5]));
INSTANTIATE_TEST_SUITE_P(DownloadApi, GatewayFileDownloadTest, testing::Values(APIS[3]));

}  // namespace
}  // namespace GatewayService
