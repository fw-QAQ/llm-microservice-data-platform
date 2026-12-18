#include <array>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include <unistd.h>

#include <bite_scaffold/json_util.h>
#include <bite_scaffold/log.h>
#include <bite_scaffold/rpc.h>
#include <brpc/controller.h>
#include <httplib.h>

#include "aiService.pb.h"
#include "dbService.pb.h"
#include "errorHandler.h"
#include "fileService.pb.h"
#include "gatewayServiceImpl.h"
#include "userService.pb.h"

namespace GatewayService {
namespace {

// HTTP 层自有错误沿用 API.md 的 400/500/503；后端 RPC 业务错误码原样返回，二者不推导 HTTP 状态。
static constexpr int INVALID_REQUEST = 400;
static constexpr int INTERNAL_ERROR = 500;
static constexpr int SERVICE_UNAVAILABLE = 503;
static constexpr int USER_RPC_TIMEOUT_MS = 5000;
static constexpr int FILE_RPC_TIMEOUT_MS = 30000;
static constexpr int DEFAULT_PAGE_NUMBER = 1;
static constexpr int DEFAULT_PAGE_SIZE = 50;
namespace userRpc = chat2Data::userService;
namespace fileRpc = chat2Data::fileService;
namespace aiRpc = chat2Data::AiService;
static constexpr int AI_RPC_TIMEOUT_MS = 30000;
static constexpr int AI_CONNECT_SECONDS = 10;
static constexpr int AI_READ_SECONDS = 300;
static constexpr int AI_WRITE_SECONDS = 30;
namespace dbRpc = chat2Data::DatabaseService;
static constexpr int DB_RPC_TIMEOUT_MS = 30000;

bool sendJsonResponse(httplib::Response& response, const Json::Value& responseJson,
                      int status = httplib::StatusCode::OK_200) {
    std::string body;
    if (!bitejson::serialize(responseJson, &body)) {
        ERR("{}", "网关响应 JSON 序列化失败");
        Json::Value errorJson(Json::objectValue);
        errorJson["requestId"] = responseJson.get("requestId", "");
        errorJson["errorCode"] = INTERNAL_ERROR;
        errorJson["errorMsg"] = "响应序列化失败";
        response.status = httplib::StatusCode::InternalServerError_500;
        // 使用同一脚手架接口序列化最小错误对象；连错误正文也无法生成时交由 HTTP 框架处理异常。
        if (!bitejson::serialize(errorJson, &body)) {
            throw std::runtime_error("网关错误响应 JSON 序列化失败");
        }
        response.set_content(body, "application/json; charset=utf-8");
        return false;
    }
    response.status = status;
    response.set_content(body, "application/json; charset=utf-8");
    return true;
}

void sendErrorResponse(httplib::Response& response, const std::string& requestId, int errorCode,
                       const std::string& errorMsg, int status = httplib::StatusCode::OK_200) {
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = errorCode;
    responseJson["errorMsg"] = errorMsg;
    sendJsonResponse(response, responseJson, status);
}

bool parseJsonRequest(const httplib::Request& request, httplib::Response& response,
                      std::initializer_list<const char*> fields, Json::Value& requestJson) {
    //1.只处理 HTTP JSON 结构；格式、长度和业务字段空值继续由对应业务层校验
    std::string parseError;
    if (!bitejson::unserialize(request.body, &requestJson, &parseError) || !requestJson.isObject()) {
        // 解析器错误可能引用请求正文，日志不记录 parseError，避免暴露密码或验证码。
        WRN("网关请求不是有效 JSON 对象: path={}", request.path);
        sendErrorResponse(response, "", INVALID_REQUEST, "请求体必须是 JSON 对象",
                          httplib::StatusCode::BadRequest_400);
        return false;
    }
    const std::string requestId = requestJson["requestId"].isString()
        ? requestJson["requestId"].asString() : "";
    if (requestId.empty()) {
        WRN("网关请求缺少字符串请求 ID: path={}", request.path);
        sendErrorResponse(response, "", INVALID_REQUEST, "requestId 必须是非空字符串",
                          httplib::StatusCode::BadRequest_400);
        return false;
    }
    //2.必填字段必须存在且类型正确，不用 asString 隐式转换数字、布尔或 null
    for (const char* field : fields) {
        if (!requestJson[field].isString()) {
            WRN("网关请求字段类型错误: requestId={}, field={}", requestId, field);
            sendErrorResponse(response, requestId, INVALID_REQUEST, std::string(field) + " 必须是字符串",
                              httplib::StatusCode::BadRequest_400);
            return false;
        }
    }
    return true;
}

bool parseQueryRequest(const httplib::Request& request, httplib::Response& response,
                       std::initializer_list<const char*> fields) {
    const std::string requestId = request.get_param_value("requestId");
    // 查询参数已经由 httplib 解码；拒绝重复值，避免鉴权和业务读取不同的参数。
    for (const char* field : fields) {
        if (request.get_param_value_count(field) != 1 || requestId.empty()) {
            WRN("网关请求查询参数缺失或重复: requestId={}, field={}", requestId, field);
            sendErrorResponse(response, requestId, INVALID_REQUEST, std::string(field) + " 必须唯一且提供 requestId",
                              httplib::StatusCode::BadRequest_400);
            return false;
        }
    }
    return true;
}

template <typename RpcResponse>
bool checkRpcResponse(const brpc::Controller& controller, const RpcResponse& rpcResponse,
                      const std::string& requestId, const char* method, httplib::Response& response,
                      const char* service = "用户服务") {
    //1.通信失败不读取 Proto 默认成功码，也不将 RPC 错误直接当作 HTTP 状态码
    if (controller.Failed()) {
        ERR("网关 RPC 通信失败: requestId={}, service={}, method={}, rpcError={}",
            requestId, service, method, controller.ErrorCode());
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, std::string(service) + "不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return false;
    }
    //2.业务失败保持原始错误码和错误描述，HTTP 响应沿用入口请求 ID
    if (rpcResponse.error_code() != static_cast<int>(chat2Data::ErrorCode::SUCCESS)) {
        WRN("网关 RPC 业务失败: requestId={}, service={}, method={}, errorCode={}",
            requestId, service, method, rpcResponse.error_code());
        sendErrorResponse(response, requestId, rpcResponse.error_code(), rpcResponse.error_msg());
        return false;
    }
    return true;
}

/** @brief 流建立后按请求 ID 记录失败，向客户端发送单行错误事件并结束分块，写入失败返回 false。 */
bool sendStreamError(httplib::DataSink& sink, const std::string& requestId, const std::string& message) {
    ERR("网关 AI 消息流异常: requestId={}", requestId);
    // 封装库对对象默认缩进换行。只编码错误字符串，确保引号和换行不破坏 SSE 事件边界。
    std::string quoted;
    if (!bitejson::serialize(Json::Value(message), &quoted)) {
        return false;
    }
    const std::string event = "data: {\"error\":" + quoted + "}\n\n";
    if (!sink.write(event.data(), event.size())) {
        return false;
    }
    sink.done();
    return true;
}

}  // namespace

// 两个 shared_ptr 按值接收后移入成员，接口对象与构建器共享组件的所有权，避免额外增加引用计数。
GatewayServiceImpl::GatewayServiceImpl(std::shared_ptr<biterpc::SvcChannels> serviceChannels,
                                       std::shared_ptr<bitesvc::SvcWatcher> serviceWatcher,
                                       const std::string& userServiceName, const std::string& fileServiceName,
                                       const std::string& dbServiceName, const std::string& aiServiceName)
    : _serviceChannels(std::move(serviceChannels)),
      _serviceWatcher(std::move(serviceWatcher)),
      _userServiceName(userServiceName),
      _fileServiceName(fileServiceName),
      _aiServiceName(aiServiceName),
      _dbServiceName(dbServiceName),
      _exePath("/www") {
    //1.检查共享组件的前置条件，组件引用必须覆盖路由回调的整个生存期
    if (!_serviceChannels) {
        ERR("网关接口初始化失败: {}", "服务信道管理器为空");
        throw std::invalid_argument("服务信道管理器不能为空");
    }
    if (!_serviceWatcher) {
        ERR("网关接口初始化失败: {}", "服务发现对象为空");
        throw std::invalid_argument("服务发现对象不能为空");
    }
    if (_userServiceName.empty() || _userServiceName.find('/') != std::string::npos) {
        ERR("{}", "网关接口初始化失败: 用户服务名称为空或包含路径分隔符");
        throw std::invalid_argument("用户服务名称不能为空或包含路径分隔符");
    }
    if (_fileServiceName.empty() || _fileServiceName.find('/') != std::string::npos) {
        ERR("{}", "网关接口初始化失败: 文件服务名称为空或包含路径分隔符");
        throw std::invalid_argument("文件服务名称不能为空或包含路径分隔符");
    }

    if (_aiServiceName.empty() || _aiServiceName.find('/') != std::string::npos) {
        throw std::invalid_argument("AI 服务名称不能为空或包含路径分隔符");
    }
    if (_dbServiceName.empty() || _dbServiceName.find('/') != std::string::npos) {
        throw std::invalid_argument("数据库服务名称不能为空或包含路径分隔符");
    }

    //2.根据可执行文件位置解析静态资源目录，失败时使用构造时设置的 /www
    // /proc/self/exe 是 Linux 提供的符号链接，指向当前进程的可执行文件，不受启动工作目录影响。
    // PATH_MAX 是系统头文件定义的路径缓冲区上限；std::array 管理定长缓冲区，避免裸数组。
    std::array<char, PATH_MAX> executablePathBuffer{};
    // readlink 返回实际写入的字节数，失败返回 -1，且不会自动补 '\0'；后续必须按返回长度构造字符串。
    // 返回值等于缓冲区容量时，可能发生截断，不能把这段不完整的路径用于定位静态资源。
    const auto count = ::readlink("/proc/self/exe", executablePathBuffer.data(), executablePathBuffer.size());
    if (count < 0) {
        const auto errorNumber = errno;
        WRN("获取可执行文件路径失败: {}，使用默认静态资源目录: {}", std::strerror(errorNumber), _exePath);
    } else if (static_cast<std::size_t>(count) == executablePathBuffer.size()) {
        WRN("可执行文件路径超出缓冲区容量，使用默认静态资源目录: {}", _exePath);
    } else {
        // 按 count 个有效字节构造字符串；日志也使用这个字符串，不把原始缓冲区当作 C 字符串读取。
        const std::string executablePath(executablePathBuffer.data(), static_cast<std::size_t>(count));
        const auto lastSlash = executablePath.find_last_of('/');
        if (lastSlash == std::string::npos) {
            WRN("可执行文件路径缺少目录部分: {}，使用默认静态资源目录: {}", executablePath, _exePath);
        } else {
            _exePath = executablePath.substr(0, lastSlash) + "/www";
            INF("可执行文件路径: {}", executablePath);
        }
    }
    INF("网关接口对象初始化完成，静态资源目录: {}", _exePath);
}

void GatewayServiceImpl::setServiceDiscovery(std::shared_ptr<biterpc::SvcChannels> serviceChannels,
    std::shared_ptr<bitesvc::SvcWatcher> serviceWatcher) {
    // 调用方仅在旧 HTTP 请求全部结束、下一轮尚未监听时切换组件，路由捕获的 this 地址保持不变。
    if (!serviceChannels || !serviceWatcher) {
        throw std::invalid_argument("网关服务发现组件不能为空");
    }
    _serviceChannels = std::move(serviceChannels);
    _serviceWatcher = std::move(serviceWatcher);
    INF("{}", "网关接口已切换到新一轮服务发现组件");
}

void GatewayServiceImpl::bindRoutes(httplib::Server& server) {
    //1.确认 HTTP 尚未运行，路由和静态目录均在监听前一次性配置
    if (server.is_running()) {
        ERR("网关路由绑定失败: {}", "HTTP 服务器已经运行");
        throw std::logic_error("必须在 HTTP 服务器启动前绑定路由");
    }

    //2.挂载静态页面目录，目录缺失只影响页面文件，不阻止 API 路由注册
    // set_mount_point 将 URL 根路径映射到静态目录；目录不存在时返回 false，不会阻止后续 API 注册。
    if (server.set_mount_point("/", _exePath)) {
        INF("网关静态资源目录挂载完成: {}", _exePath);
    } else {
        WRN("网关静态资源目录不存在或无法挂载: {}，继续注册 HTTP 接口", _exePath);
    }

    //3.按模块注册健康检查和业务路由，具体处理约定记录在头文件
    // 每条路由直接调用对应处理方法，便于对照 API.md 查看 HTTP 方法、路径和处理逻辑。
    // Lambda 捕获 this，接口对象由 GatewayServer 独占持有，停服并回收请求线程后才销毁。
    // 查询参数由 httplib 单独解析，绑定路径不包含 ? 后面的内容。

    // 健康检查接口（1 个）。
    server.Get("/health", [this](const httplib::Request& request, httplib::Response& response) {
        health(request, response);
    });

    // 用户服务接口（9 个）。
    server.Post("/api/user/valid/nickname", [this](const httplib::Request& request, httplib::Response& response) {
        handleValidNickname(request, response);
    });
    server.Post("/api/user/valid/email", [this](const httplib::Request& request, httplib::Response& response) {
        handleValidEmail(request, response);
    });
    server.Post("/api/user/register", [this](const httplib::Request& request, httplib::Response& response) {
        handleUserRegister(request, response);
    });
    server.Post("/api/user/passwd/login", [this](const httplib::Request& request, httplib::Response& response) {
        handlePasswordLogin(request, response);
    });
    server.Post("/api/user/code", [this](const httplib::Request& request, httplib::Response& response) {
        handleGetVerifyCode(request, response);
    });
    server.Post("/api/user/vcode/login", [this](const httplib::Request& request, httplib::Response& response) {
        handleVerifyCodeLogin(request, response);
    });
    server.Post("/api/user/session/login", [this](const httplib::Request& request, httplib::Response& response) {
        handleSessionLogin(request, response);
    });
    server.Post("/api/user/logout", [this](const httplib::Request& request, httplib::Response& response) {
        handleLogout(request, response);
    });
    server.Post("/api/user/info", [this](const httplib::Request& request, httplib::Response& response) {
        handleGetUserInfo(request, response);
    });

    // 文件服务接口（11 个）。
    server.Post("/api/file/upload/info", [this](const httplib::Request& request, httplib::Response& response) {
        uploadFileInfo(request, response);
    });
    server.Get("/api/file/info", [this](const httplib::Request& request, httplib::Response& response) {
        getFileInfo(request, response);
    });
    server.Post("/api/file/upload", [this](const httplib::Request& request, httplib::Response& response) {
        uploadFile(request, response);
    });
    server.Get("/api/file/download", [this](const httplib::Request& request, httplib::Response& response) {
        downloadFile(request, response);
    });
    // :fileId 对应 API.md 的 {fileId}，处理方法通过 request.path_params 读取。
    server.Delete("/api/file/:fileId", [this](const httplib::Request& request, httplib::Response& response) {
        deleteFile(request, response);
    });
    server.Post("/api/file/preview", [this](const httplib::Request& request, httplib::Response& response) {
        previewExcel(request, response);
    });
    server.Post("/api/file/list", [this](const httplib::Request& request, httplib::Response& response) {
        getFileList(request, response);
    });
    server.Post("/api/file/chat/map", [this](const httplib::Request& request, httplib::Response& response) {
        mapFileToChat(request, response);
    });
    server.Post("/api/file/sqlite/upload", [this](const httplib::Request& request, httplib::Response& response) {
        uploadSqlite(request, response);
    });
    server.Get("/api/file/sqlite/info", [this](const httplib::Request& request, httplib::Response& response) {
        getSqliteFile(request, response);
    });
    server.Get("/api/file/worksheet/tables", [this](const httplib::Request& request, httplib::Response& response) {
        getWorksheetDbTables(request, response);
    });

    // 存储服务接口（5 个）。
    server.Post("/api/db/connect", [this](const httplib::Request& request, httplib::Response& response) {
        connectDatabase(request, response);
    });
    server.Post("/api/db/disconnect", [this](const httplib::Request& request, httplib::Response& response) {
        disconnectDatabase(request, response);
    });
    server.Get("/api/db/tables", [this](const httplib::Request& request, httplib::Response& response) {
        getDatabaseTables(request, response);
    });
    server.Post("/api/db/table/data", [this](const httplib::Request& request, httplib::Response& response) {
        getTableData(request, response);
    });
    server.Post("/api/db/connection/status", [this](const httplib::Request& request, httplib::Response& response) {
        getConnectionStatus(request, response);
    });

    // AI 服务接口（6 个）。
    server.Post("/api/ai/models", [this](const httplib::Request& request, httplib::Response& response) {
        handleGetModels(request, response);
    });
    server.Post("/api/ai/session/create", [this](const httplib::Request& request, httplib::Response& response) {
        handleCreateChatSession(request, response);
    });
    server.Post("/api/ai/chatSessionLists", [this](const httplib::Request& request, httplib::Response& response) {
        handleGetChatSessionLists(request, response);
    });
    server.Post("/api/ai/history", [this](const httplib::Request& request, httplib::Response& response) {
        handleGetHistory(request, response);
    });
    server.Post("/api/ai/delete", [this](const httplib::Request& request, httplib::Response& response) {
        handleDeleteChatSession(request, response);
    });
    server.Post("/api/ai/sendStreamMessage", [this](const httplib::Request& request, httplib::Response& response) {
        sendStreamMessage(request, response);
    });
    INF("{}", "网关 32 条 HTTP 路由绑定完成");
}

void GatewayServiceImpl::health(const httplib::Request& request, httplib::Response& response) const {
    DBG("网关健康检查: {} {}", request.method, request.path);
    // system_clock::now() 获取系统当前日历时间，返回 time_point，适合生成与外部系统对照的时间戳。
    // time_since_epoch() 将时间点变为距该时钟纪元的 duration；当前 Linux 实现的纪元为
    // 1970-01-01 00:00:00 UTC，此时 now 仍带有时钟自身的时间单位，并不是已经换算好的整数秒数。
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    // duration_cast<seconds> 显式把时间间隔统一为秒，舍去当前正时间戳中不足一秒的部分。
    // count() 再从 seconds 对象中取出整数秒数；API.md 的 timestamp 使用这个 Unix 秒级数值。
    const auto timestamp = std::chrono::duration_cast<std::chrono::seconds>(now).count();
    // objectValue 指定 JSON 对象类型，后续通过字段名依次写入健康检查响应的三个成员。
    Json::Value result(Json::objectValue);
    result["status"] = "healthy";
    result["service"] = "GatewayService";
    // 显式使用 JSON 的 64 位有符号整数表示秒数，避免将时间戳缩窄为 32 位整数。
    result["timestamp"] = Json::Int64(timestamp);

    std::string body;
    // serialize 的布尔返回值表示序列化是否成功，第二个参数是接收 JSON 文本的输出指针。
    // 失败时交由异常处理流程接管，不将缺失或不完整的 JSON 当作正常健康响应发送。
    if (!bitejson::serialize(result, &body)) {
        ERR("网关健康检查失败: {}", "健康状态 JSON 序列化失败");
        throw std::runtime_error("健康状态 JSON 序列化失败");
    }
    // status 只设置 HTTP 状态码；set_content 同时设置响应正文和 Content-Type 响应头。
    // 健康检查按 API.md 返回上述三个字段，不额外引入业务 errorCode。
    response.status = httplib::StatusCode::OK_200;
    response.set_content(body, "application/json; charset=utf-8");
}

void GatewayServiceImpl::handleValidNickname(const httplib::Request& request, httplib::Response& response) const {
    //1.解析 JSON 请求并读取协议字段，业务取值约束交给用户业务层
    Json::Value requestJson;
    if (!parseJsonRequest(request, response, {"nickname"}, requestJson)) {
        return;
    }
    const std::string requestId = requestJson["requestId"].asString();
    const std::string nickname = requestJson["nickname"].asString();

    //2.取得本次调用的共享信道，Stub 借用其指针；局部 shared_ptr 覆盖整个同步 RPC 期间
    auto channel = _serviceChannels->getNode(_userServiceName);
    if (!channel) {
        ERR("网关没有可用的用户服务节点: requestId={}, service={}", requestId, _userServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "用户服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return;
    }
    userRpc::UserService_Stub stub(channel.get());

    //3.构建并调用 ValidNickname，done 为 nullptr 表示同步完成后再读取响应
    userRpc::ValidNicknameRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_nickname(nickname);
    userRpc::ValidNicknameResponse rpcResponse;
    brpc::Controller controller;
    // 控制本次 RPC 的毫秒超时且禁用重试，不改变共享 Channel 配置，支持并发请求。
    controller.set_timeout_ms(USER_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.ValidNickname(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "ValidNickname", response)) {
        return;
    }

    //4.只返回协议约定的公开结果，成功 errorMsg 固定为空
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    if (sendJsonResponse(response, responseJson)) {
        INF("网关用户接口完成: requestId={}, method=ValidNickname", requestId);
    }
}

void GatewayServiceImpl::handleValidEmail(const httplib::Request& request, httplib::Response& response) const {
    //1.解析 JSON 请求并读取协议字段，业务取值约束交给用户业务层
    Json::Value requestJson;
    if (!parseJsonRequest(request, response, {"email"}, requestJson)) {
        return;
    }
    const std::string requestId = requestJson["requestId"].asString();
    const std::string email = requestJson["email"].asString();

    //2.取得本次调用的共享信道，Stub 借用其指针；局部 shared_ptr 覆盖整个同步 RPC 期间
    auto channel = _serviceChannels->getNode(_userServiceName);
    if (!channel) {
        ERR("网关没有可用的用户服务节点: requestId={}, service={}", requestId, _userServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "用户服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return;
    }
    userRpc::UserService_Stub stub(channel.get());

    //3.构建并调用 ValidEmail，done 为 nullptr 表示同步完成后再读取响应
    userRpc::ValidEmailRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_email(email);
    userRpc::ValidEmailResponse rpcResponse;
    brpc::Controller controller;
    // 控制本次 RPC 的毫秒超时且禁用重试，不改变共享 Channel 配置，支持并发请求。
    controller.set_timeout_ms(USER_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.ValidEmail(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "ValidEmail", response)) {
        return;
    }

    //4.只返回协议约定的公开结果，成功 errorMsg 固定为空
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    if (sendJsonResponse(response, responseJson)) {
        INF("网关用户接口完成: requestId={}, method=ValidEmail", requestId);
    }
}

void GatewayServiceImpl::handleUserRegister(const httplib::Request& request, httplib::Response& response) const {
    //1.解析 JSON 请求并读取协议字段，业务取值约束交给用户业务层
    Json::Value requestJson;
    if (!parseJsonRequest(request, response, {"nickname", "password", "email"}, requestJson)) {
        return;
    }
    const std::string requestId = requestJson["requestId"].asString();
    const std::string nickname = requestJson["nickname"].asString();
    const std::string password = requestJson["password"].asString();
    const std::string email = requestJson["email"].asString();

    //2.取得本次调用的共享信道，Stub 借用其指针；局部 shared_ptr 覆盖整个同步 RPC 期间
    auto channel = _serviceChannels->getNode(_userServiceName);
    if (!channel) {
        ERR("网关没有可用的用户服务节点: requestId={}, service={}", requestId, _userServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "用户服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return;
    }
    userRpc::UserService_Stub stub(channel.get());

    //3.构建并调用 UserRegister，done 为 nullptr 表示同步完成后再读取响应
    userRpc::UserRegisterRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_nickname(nickname);
    rpcRequest.set_password(password);
    rpcRequest.set_email(email);
    userRpc::UserRegisterResponse rpcResponse;
    brpc::Controller controller;
    // 控制本次 RPC 的毫秒超时且禁用重试，不改变共享 Channel 配置，支持并发请求。
    controller.set_timeout_ms(USER_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.UserRegister(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "UserRegister", response)) {
        return;
    }

    //4.只返回协议约定的公开结果，成功 errorMsg 固定为空
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    if (sendJsonResponse(response, responseJson)) {
        INF("网关用户接口完成: requestId={}, method=UserRegister", requestId);
    }
}

void GatewayServiceImpl::handlePasswordLogin(const httplib::Request& request, httplib::Response& response) const {
    //1.解析 JSON 请求并读取协议字段，业务取值约束交给用户业务层
    Json::Value requestJson;
    if (!parseJsonRequest(request, response, {"username", "password"}, requestJson)) {
        return;
    }
    const std::string requestId = requestJson["requestId"].asString();
    const std::string username = requestJson["username"].asString();
    const std::string password = requestJson["password"].asString();

    //2.取得本次调用的共享信道，Stub 借用其指针；局部 shared_ptr 覆盖整个同步 RPC 期间
    auto channel = _serviceChannels->getNode(_userServiceName);
    if (!channel) {
        ERR("网关没有可用的用户服务节点: requestId={}, service={}", requestId, _userServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "用户服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return;
    }
    userRpc::UserService_Stub stub(channel.get());

    //3.构建并调用 PasswdLogin，done 为 nullptr 表示同步完成后再读取响应
    userRpc::PasswdLoginRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_username(username);
    rpcRequest.set_password(password);
    userRpc::PasswdLoginResponse rpcResponse;
    brpc::Controller controller;
    // 控制本次 RPC 的毫秒超时且禁用重试，不改变共享 Channel 配置，支持并发请求。
    controller.set_timeout_ms(USER_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.PasswdLogin(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "PasswdLogin", response)) {
        return;
    }

    //4.只返回协议约定的公开结果，成功 errorMsg 固定为空
    if (!rpcResponse.has_result() || rpcResponse.result().session_id().empty()) {
        ERR("用户服务成功响应缺少结果: requestId={}, method=PasswdLogin", requestId);
        sendErrorResponse(response, requestId, INTERNAL_ERROR, "用户服务响应无效",
                          httplib::StatusCode::InternalServerError_500);
        return;
    }
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    responseJson["result"]["sessionId"] = rpcResponse.result().session_id();
    if (sendJsonResponse(response, responseJson)) {
        INF("网关用户接口完成: requestId={}, method=PasswdLogin", requestId);
    }
}

void GatewayServiceImpl::handleGetVerifyCode(const httplib::Request& request, httplib::Response& response) const {
    //1.解析 JSON 请求并读取协议字段，业务取值约束交给用户业务层
    Json::Value requestJson;
    if (!parseJsonRequest(request, response, {"email"}, requestJson)) {
        return;
    }
    const std::string requestId = requestJson["requestId"].asString();
    const std::string email = requestJson["email"].asString();

    //2.取得本次调用的共享信道，Stub 借用其指针；局部 shared_ptr 覆盖整个同步 RPC 期间
    auto channel = _serviceChannels->getNode(_userServiceName);
    if (!channel) {
        ERR("网关没有可用的用户服务节点: requestId={}, service={}", requestId, _userServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "用户服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return;
    }
    userRpc::UserService_Stub stub(channel.get());

    //3.构建并调用 GetCode，done 为 nullptr 表示同步完成后再读取响应
    userRpc::GetCodeRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_email(email);
    userRpc::GetCodeResponse rpcResponse;
    brpc::Controller controller;
    // 控制本次 RPC 的毫秒超时且禁用重试，不改变共享 Channel 配置，支持并发请求。
    controller.set_timeout_ms(USER_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.GetCode(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "GetCode", response)) {
        return;
    }

    //4.只返回协议约定的公开结果，成功 errorMsg 固定为空
    if (!rpcResponse.has_result() || rpcResponse.result().code_id().empty()) {
        ERR("用户服务成功响应缺少结果: requestId={}, method=GetCode", requestId);
        sendErrorResponse(response, requestId, INTERNAL_ERROR, "用户服务响应无效",
                          httplib::StatusCode::InternalServerError_500);
        return;
    }
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    responseJson["result"]["codeId"] = rpcResponse.result().code_id();
    if (sendJsonResponse(response, responseJson)) {
        INF("网关用户接口完成: requestId={}, method=GetCode", requestId);
    }
}

void GatewayServiceImpl::handleVerifyCodeLogin(const httplib::Request& request, httplib::Response& response) const {
    //1.解析 JSON 请求并读取协议字段，业务取值约束交给用户业务层
    Json::Value requestJson;
    if (!parseJsonRequest(request, response, {"email", "verifyCode", "codeId"}, requestJson)) {
        return;
    }
    const std::string requestId = requestJson["requestId"].asString();
    const std::string email = requestJson["email"].asString();
    const std::string verifyCode = requestJson["verifyCode"].asString();
    const std::string codeId = requestJson["codeId"].asString();

    //2.取得本次调用的共享信道，Stub 借用其指针；局部 shared_ptr 覆盖整个同步 RPC 期间
    auto channel = _serviceChannels->getNode(_userServiceName);
    if (!channel) {
        ERR("网关没有可用的用户服务节点: requestId={}, service={}", requestId, _userServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "用户服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return;
    }
    userRpc::UserService_Stub stub(channel.get());

    //3.构建并调用 VcodeLogin，done 为 nullptr 表示同步完成后再读取响应
    userRpc::VcodeLoginRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_email(email);
    rpcRequest.set_verify_code(verifyCode);
    rpcRequest.set_code_id(codeId);
    userRpc::VcodeLoginResponse rpcResponse;
    brpc::Controller controller;
    // 控制本次 RPC 的毫秒超时且禁用重试，不改变共享 Channel 配置，支持并发请求。
    controller.set_timeout_ms(USER_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.VcodeLogin(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "VcodeLogin", response)) {
        return;
    }

    //4.只返回协议约定的公开结果，成功 errorMsg 固定为空
    if (!rpcResponse.has_result() || rpcResponse.result().session_id().empty()) {
        ERR("用户服务成功响应缺少结果: requestId={}, method=VcodeLogin", requestId);
        sendErrorResponse(response, requestId, INTERNAL_ERROR, "用户服务响应无效",
                          httplib::StatusCode::InternalServerError_500);
        return;
    }
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    responseJson["result"]["sessionId"] = rpcResponse.result().session_id();
    if (sendJsonResponse(response, responseJson)) {
        INF("网关用户接口完成: requestId={}, method=VcodeLogin", requestId);
    }
}

void GatewayServiceImpl::handleSessionLogin(const httplib::Request& request, httplib::Response& response) const {
    //1.解析 JSON 请求并读取协议字段，业务取值约束交给用户业务层
    Json::Value requestJson;
    if (!parseJsonRequest(request, response, {"sessionId"}, requestJson)) {
        return;
    }
    const std::string requestId = requestJson["requestId"].asString();
    const std::string sessionId = requestJson["sessionId"].asString();

    //2.取得本次调用的共享信道，Stub 借用其指针；局部 shared_ptr 覆盖整个同步 RPC 期间
    auto channel = _serviceChannels->getNode(_userServiceName);
    if (!channel) {
        ERR("网关没有可用的用户服务节点: requestId={}, service={}", requestId, _userServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "用户服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return;
    }
    userRpc::UserService_Stub stub(channel.get());

    //3.构建并调用 SessionLogin，done 为 nullptr 表示同步完成后再读取响应
    userRpc::SessionLoginRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_session_id(sessionId);
    userRpc::SessionLoginResponse rpcResponse;
    brpc::Controller controller;
    // 控制本次 RPC 的毫秒超时且禁用重试，不改变共享 Channel 配置，支持并发请求。
    controller.set_timeout_ms(USER_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.SessionLogin(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "SessionLogin", response)) {
        return;
    }

    //4.只返回协议约定的公开结果，成功 errorMsg 固定为空
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    if (sendJsonResponse(response, responseJson)) {
        INF("网关用户接口完成: requestId={}, method=SessionLogin", requestId);
    }
}

void GatewayServiceImpl::handleLogout(const httplib::Request& request, httplib::Response& response) const {
    //1.解析 JSON 请求并读取协议字段，业务取值约束交给用户业务层
    Json::Value requestJson;
    if (!parseJsonRequest(request, response, {"sessionId"}, requestJson)) {
        return;
    }
    const std::string requestId = requestJson["requestId"].asString();
    const std::string sessionId = requestJson["sessionId"].asString();

    //2.取得本次调用的共享信道，Stub 借用其指针；局部 shared_ptr 覆盖整个同步 RPC 期间
    auto channel = _serviceChannels->getNode(_userServiceName);
    if (!channel) {
        ERR("网关没有可用的用户服务节点: requestId={}, service={}", requestId, _userServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "用户服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return;
    }
    userRpc::UserService_Stub stub(channel.get());

    //3.先通过 IsSessionValid 鉴权，失败时立即结束，不发送后续业务 RPC
    userRpc::IsSessionValidRequest validRequest;
    validRequest.set_request_id(requestId);
    validRequest.set_session_id(sessionId);
    userRpc::IsSessionValidResponse validResponse;
    brpc::Controller validController;
    // 超时单位为毫秒；关闭自动重试，避免网络故障时重复执行有副作用的用户操作。
    validController.set_timeout_ms(USER_RPC_TIMEOUT_MS);
    validController.set_max_retry(0);
    stub.IsSessionValid(&validController, &validRequest, &validResponse, nullptr);
    if (!checkRpcResponse(validController, validResponse, requestId, "IsSessionValid", response)) {
        return;
    }
    if (!validResponse.is_valid()) {
        WRN("网关用户鉴权失败: requestId={}, reason=会话不存在或已失效", requestId);
        sendErrorResponse(response, requestId, static_cast<int>(chat2Data::ErrorCode::USER_SESSION_INVALID),
                          "登录会话不存在或已失效", httplib::StatusCode::Unauthorized_401);
        return;
    }
    if (validResponse.user_id().empty()) {
        ERR("网关用户鉴权响应缺少用户 ID: requestId={}", requestId);
        sendErrorResponse(response, requestId, INTERNAL_ERROR, "用户服务响应无效",
                          httplib::StatusCode::InternalServerError_500);
        return;
    }

    //4.构建并调用 Logout，done 为 nullptr 表示同步完成后再读取响应
    userRpc::LogoutRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_session_id(sessionId);
    userRpc::LogoutResponse rpcResponse;
    brpc::Controller controller;
    // 控制本次 RPC 的毫秒超时且禁用重试，不改变共享 Channel 配置，支持并发请求。
    controller.set_timeout_ms(USER_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.Logout(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "Logout", response)) {
        return;
    }

    //5.只返回协议约定的公开结果，成功 errorMsg 固定为空
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    if (sendJsonResponse(response, responseJson)) {
        INF("网关用户接口完成: requestId={}, method=Logout", requestId);
    }
}

void GatewayServiceImpl::handleGetUserInfo(const httplib::Request& request, httplib::Response& response) const {
    //1.本接口按 API.md 从 POST URL 查询参数读取，不能从 JSON 正文替代必填参数
    const std::string requestId = request.get_param_value("requestId");
    if (requestId.empty() || request.get_param_value_count("requestId") != 1
        || request.get_param_value_count("sessionId") != 1 || request.get_param_value_count("userId") != 1) {
        WRN("获取用户信息的查询参数缺失或重复: requestId={}", requestId);
        sendErrorResponse(response, requestId, INVALID_REQUEST, "必须提供唯一的 requestId、sessionId 和 userId",
                          httplib::StatusCode::BadRequest_400);
        return;
    }
    const std::string sessionId = request.get_param_value("sessionId");
    const std::string userId = request.get_param_value("userId");

    //2.取得本次调用的共享信道，Stub 借用其指针；局部 shared_ptr 覆盖整个同步 RPC 期间
    auto channel = _serviceChannels->getNode(_userServiceName);
    if (!channel) {
        ERR("网关没有可用的用户服务节点: requestId={}, service={}", requestId, _userServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "用户服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return;
    }
    userRpc::UserService_Stub stub(channel.get());

    //3.先通过 IsSessionValid 鉴权，失败时立即结束，不发送后续业务 RPC
    userRpc::IsSessionValidRequest validRequest;
    validRequest.set_request_id(requestId);
    validRequest.set_session_id(sessionId);
    userRpc::IsSessionValidResponse validResponse;
    brpc::Controller validController;
    // 超时单位为毫秒；关闭自动重试，避免网络故障时重复执行有副作用的用户操作。
    validController.set_timeout_ms(USER_RPC_TIMEOUT_MS);
    validController.set_max_retry(0);
    stub.IsSessionValid(&validController, &validRequest, &validResponse, nullptr);
    if (!checkRpcResponse(validController, validResponse, requestId, "IsSessionValid", response)) {
        return;
    }
    if (!validResponse.is_valid()) {
        WRN("网关用户鉴权失败: requestId={}, reason=会话不存在或已失效", requestId);
        sendErrorResponse(response, requestId, static_cast<int>(chat2Data::ErrorCode::USER_SESSION_INVALID),
                          "登录会话不存在或已失效", httplib::StatusCode::Unauthorized_401);
        return;
    }
    if (validResponse.user_id().empty()) {
        ERR("网关用户鉴权响应缺少用户 ID: requestId={}", requestId);
        sendErrorResponse(response, requestId, INTERNAL_ERROR, "用户服务响应无效",
                          httplib::StatusCode::InternalServerError_500);
        return;
    }

    //4.构建并调用 GetUserInfo，done 为 nullptr 表示同步完成后再读取响应
    userRpc::GetUserInfoRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_session_id(sessionId);
    rpcRequest.set_user_id(userId);
    userRpc::GetUserInfoResponse rpcResponse;
    brpc::Controller controller;
    // 控制本次 RPC 的毫秒超时且禁用重试，不改变共享 Channel 配置，支持并发请求。
    controller.set_timeout_ms(USER_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.GetUserInfo(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "GetUserInfo", response)) {
        return;
    }

    //5.只返回协议约定的公开结果，成功 errorMsg 固定为空
    if (!rpcResponse.has_result()
        || !rpcResponse.result().has_user_info() || rpcResponse.result().user_info().user_id().empty()) {
        ERR("用户服务成功响应缺少结果: requestId={}, method=GetUserInfo", requestId);
        sendErrorResponse(response, requestId, INTERNAL_ERROR, "用户服务响应无效",
                          httplib::StatusCode::InternalServerError_500);
        return;
    }
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    const auto& userInfo = rpcResponse.result().user_info();
    responseJson["result"]["userInfo"]["userId"] = userInfo.user_id();
    responseJson["result"]["userInfo"]["nickname"] = userInfo.nickname();
    responseJson["result"]["userInfo"]["email"] = userInfo.email();
    if (sendJsonResponse(response, responseJson)) {
        INF("网关用户接口完成: requestId={}, method=GetUserInfo", requestId);
    }
}

bool GatewayServiceImpl::authenticateSession(const std::string& requestId, const std::string& sessionId,
                                              std::string& userId, httplib::Response& response) const {
    //1.通过用户服务校验登录会话，信道引用覆盖本次同步 RPC
    auto channel = _serviceChannels->getNode(_userServiceName);
    if (!channel) {
        ERR("网关没有可用的用户服务节点: requestId={}, service={}", requestId, _userServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "用户服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return false;
    }
    userRpc::UserService_Stub stub(channel.get());
    userRpc::IsSessionValidRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_session_id(sessionId);
    userRpc::IsSessionValidResponse rpcResponse;
    brpc::Controller controller;
    controller.set_timeout_ms(USER_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.IsSessionValid(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "IsSessionValid", response)) {
        return false;
    }

    //2.无效会话及时返回，不调用后续服务；可信身份只能来自鉴权结果
    if (!rpcResponse.is_valid()) {
        WRN("网关鉴权失败: requestId={}, reason=会话不存在或已失效", requestId);
        sendErrorResponse(response, requestId, static_cast<int>(chat2Data::ErrorCode::USER_SESSION_INVALID),
                          "登录会话不存在或已失效", httplib::StatusCode::Unauthorized_401);
        return false;
    }
    if (rpcResponse.user_id().empty()) {
        ERR("网关鉴权响应缺少用户 ID: requestId={}", requestId);
        sendErrorResponse(response, requestId, INTERNAL_ERROR, "用户服务响应无效",
                          httplib::StatusCode::InternalServerError_500);
        return false;
    }
    userId = rpcResponse.user_id();
    return true;
}

void GatewayServiceImpl::uploadFileInfo(const httplib::Request& request, httplib::Response& response) const {
    //1.解析元数据结构，文件名、大小及后缀的业务限制由文件服务校验
    Json::Value requestJson;
    if (!parseJsonRequest(request, response, {"sessionId"}, requestJson)) {
        return;
    }
    const std::string requestId = requestJson["requestId"].asString();
    const auto& fileInfo = requestJson["fileInfo"];
    if (!fileInfo.isObject() || !fileInfo["filename"].isString() || !fileInfo["fileExt"].isString()
        || !fileInfo["fileSize"].isIntegral() || !fileInfo["fileSize"].isInt64()
        || (requestJson.isMember("chatSessionId") && !requestJson["chatSessionId"].isString())) {
        sendErrorResponse(response, requestId, INVALID_REQUEST, "fileInfo 字段类型无效或 fileSize 超出 int64 范围",
                          httplib::StatusCode::BadRequest_400);
        return;
    }
    const std::string sessionId = requestJson["sessionId"].asString();

    //2.取得可信用户身份
    std::string userId;
    if (!authenticateSession(requestId, sessionId, userId, response)) {
        return;
    }

    //3.调用文件服务保存元数据，现有协议不含 chatSessionId，关联由独立接口完成
    auto channel = _serviceChannels->getNode(_fileServiceName);
    if (!channel) {
        ERR("网关没有可用的文件服务节点: requestId={}, service={}", requestId, _fileServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "文件服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return;
    }
    fileRpc::FileService_Stub stub(channel.get());
    fileRpc::UploadFileInfoRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_session_id(sessionId);
    rpcRequest.set_user_id(userId);
    auto& protoFileInfo = *rpcRequest.mutable_file_info();
    protoFileInfo.set_filename(fileInfo["filename"].asString());
    protoFileInfo.set_file_size(fileInfo["fileSize"].asInt64());
    protoFileInfo.set_file_ext(fileInfo["fileExt"].asString());
    fileRpc::UploadFileInfoResponse rpcResponse;
    brpc::Controller controller;
    // 文件操作包含存储及解析，超时使用 30000 毫秒；关闭重试，避免重复上传或创建元数据。
    controller.set_timeout_ms(FILE_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.UploadFileInfo(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "UploadFileInfo", response, "文件服务")) {
        return;
    }

    //4.转换成功响应，不能把缺失的文件 ID 当成上传成功
    if (!rpcResponse.has_result() || rpcResponse.result().file_id().empty()) {
        ERR("文件服务成功响应缺少文件标识: requestId={}, method=UploadFileInfo", requestId);
        sendErrorResponse(response, requestId, INTERNAL_ERROR, "文件服务响应无效",
                          httplib::StatusCode::InternalServerError_500);
        return;
    }
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    responseJson["result"]["fileId"] = rpcResponse.result().file_id();
    if (sendJsonResponse(response, responseJson)) {
        INF("网关文件接口完成: requestId={}, method=UploadFileInfo", requestId);
    }
}

void GatewayServiceImpl::getFileInfo(const httplib::Request& request, httplib::Response& response) const {
    //1.读取 URL 查询参数
    if (!parseQueryRequest(request, response, {"requestId", "sessionId", "fileId"})) {
        return;
    }
    const std::string requestId = request.get_param_value("requestId");
    const std::string sessionId = request.get_param_value("sessionId");

    //2.鉴权后取得文件服务信道
    std::string userId;
    if (!authenticateSession(requestId, sessionId, userId, response)) {
        return;
    }
    auto channel = _serviceChannels->getNode(_fileServiceName);
    if (!channel) {
        ERR("网关没有可用的文件服务节点: requestId={}, service={}", requestId, _fileServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "文件服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return;
    }

    //3.调用文件详情 RPC
    fileRpc::FileService_Stub stub(channel.get());
    fileRpc::GetFileInfoRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_session_id(sessionId);
    rpcRequest.set_user_id(userId);
    rpcRequest.set_file_id(request.get_param_value("fileId"));
    fileRpc::GetFileInfoResponse rpcResponse;
    brpc::Controller controller;
    controller.set_timeout_ms(FILE_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.GetFileInfo(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "GetFileInfo", response, "文件服务")) {
        return;
    }

    //4.逐字段组织详情，大小和秒级上传时间保留 64 位整数
    if (!rpcResponse.has_result() || rpcResponse.result().file_id().empty()) {
        ERR("文件服务成功响应缺少文件标识: requestId={}, method=GetFileInfo", requestId);
        sendErrorResponse(response, requestId, INTERNAL_ERROR, "文件服务响应无效",
                          httplib::StatusCode::InternalServerError_500);
        return;
    }
    const auto& fileInfo = rpcResponse.result();
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    auto& result = responseJson["result"];
    result["fileId"] = fileInfo.file_id();
    result["fileName"] = fileInfo.file_name();
    result["fileSize"] = static_cast<Json::Int64>(fileInfo.file_size());
    result["uploadTime"] = static_cast<Json::Int64>(fileInfo.upload_time());
    result["fileExt"] = fileInfo.file_ext();
    if (sendJsonResponse(response, responseJson)) {
        INF("网关文件接口完成: requestId={}, method=GetFileInfo", requestId);
    }
}

void GatewayServiceImpl::uploadFile(const httplib::Request& request, httplib::Response& response) const {
    //1.从查询参数读取身份和文件 ID，正文保持二进制
    if (!parseQueryRequest(request, response, {"requestId", "sessionId", "fileId"})) {
        return;
    }
    const std::string requestId = request.get_param_value("requestId");
    const std::string sessionId = request.get_param_value("sessionId");
    const std::string fileId = request.get_param_value("fileId");

    //2.鉴权后取得文件服务信道
    std::string userId;
    if (!authenticateSession(requestId, sessionId, userId, response)) {
        return;
    }
    auto channel = _serviceChannels->getNode(_fileServiceName);
    if (!channel) {
        ERR("网关没有可用的文件服务节点: requestId={}, service={}", requestId, _fileServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "文件服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return;
    }

    //3.通过附件上传原始内容，string 重载按字节长度传输，保留 NUL 字节
    fileRpc::FileService_Stub stub(channel.get());
    fileRpc::UploadFileRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_session_id(sessionId);
    rpcRequest.set_user_id(userId);
    rpcRequest.set_file_id(fileId);
    fileRpc::UploadFileResponse rpcResponse;
    brpc::Controller controller;
    controller.set_timeout_ms(FILE_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    controller.request_attachment().append(request.body);
    stub.UploadFile(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "UploadFile", response, "文件服务")) {
        return;
    }

    //4.上传 RPC 无 result，HTTP 按约定回显本次上传的文件 ID
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    responseJson["result"]["fileId"] = fileId;
    if (sendJsonResponse(response, responseJson)) {
        INF("网关文件接口完成: requestId={}, method=UploadFile", requestId);
    }
}

void GatewayServiceImpl::downloadFile(const httplib::Request& request, httplib::Response& response) const {
    //1.读取下载查询参数并鉴权
    if (!parseQueryRequest(request, response, {"requestId", "sessionId", "fileId"})) {
        return;
    }
    const std::string requestId = request.get_param_value("requestId");
    const std::string sessionId = request.get_param_value("sessionId");
    const std::string fileId = request.get_param_value("fileId");
    std::string userId;
    if (!authenticateSession(requestId, sessionId, userId, response)) {
        return;
    }
    auto channel = _serviceChannels->getNode(_fileServiceName);
    if (!channel) {
        ERR("网关没有可用的文件服务节点: requestId={}, service={}", requestId, _fileServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "文件服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return;
    }
    fileRpc::FileService_Stub stub(channel.get());

    //2.下载响应协议不含文件名，先查询详情供 Content-Disposition 使用
    fileRpc::GetFileInfoRequest infoRequest;
    infoRequest.set_request_id(requestId);
    infoRequest.set_session_id(sessionId);
    infoRequest.set_user_id(userId);
    infoRequest.set_file_id(fileId);
    fileRpc::GetFileInfoResponse infoResponse;
    brpc::Controller infoController;
    infoController.set_timeout_ms(FILE_RPC_TIMEOUT_MS);
    infoController.set_max_retry(0);
    stub.GetFileInfo(&infoController, &infoRequest, &infoResponse, nullptr);
    if (!checkRpcResponse(infoController, infoResponse, requestId, "GetFileInfo", response, "文件服务")) {
        return;
    }
    if (!infoResponse.has_result() || infoResponse.result().file_id().empty()
        || infoResponse.result().file_name().empty()) {
        ERR("文件服务成功响应缺少下载文件信息: requestId={}", requestId);
        sendErrorResponse(response, requestId, INTERNAL_ERROR, "文件服务响应无效",
                          httplib::StatusCode::InternalServerError_500);
        return;
    }
    // HTTP 引号值中的双引号和反斜线须转义；拒绝后端返回的控制字符，防止构造无效响应头。
    std::string filename;
    for (unsigned char character : infoResponse.result().file_name()) {
        if (character < 32 || character == 127) {
            ERR("文件服务返回的下载文件名含控制字符: requestId={}", requestId);
            sendErrorResponse(response, requestId, INTERNAL_ERROR, "文件服务返回的文件名无效",
                              httplib::StatusCode::InternalServerError_500);
            return;
        }
        if (character == '"' || character == '\\') {
            filename += '\\';
        }
        filename += static_cast<char>(character);
    }

    //3.同步下载，检查通信和业务响应后才能读取附件
    fileRpc::DownloadFileRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_session_id(sessionId);
    rpcRequest.set_user_id(userId);
    rpcRequest.set_file_id(fileId);
    fileRpc::DownloadFileResponse rpcResponse;
    brpc::Controller controller;
    controller.set_timeout_ms(FILE_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.DownloadFile(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "DownloadFile", response, "文件服务")) {
        return;
    }

    //4.按附件的实际长度输出二进制，错误路径始终返回 JSON
    response.status = httplib::StatusCode::OK_200;
    response.set_header("Content-Disposition", "attachment; filename=\"" + filename + "\"");
    response.set_content(controller.response_attachment().to_string(), "application/octet-stream");
    INF("网关文件接口完成: requestId={}, method=DownloadFile", requestId);
}

void GatewayServiceImpl::deleteFile(const httplib::Request& request, httplib::Response& response) const {
    //1.文件 ID 来自路径，查询参数只包含请求 ID 和登录会话
    const auto fileId = request.path_params.find("fileId");
    if (fileId == request.path_params.end() || fileId->second.empty()) {
        response.status = httplib::StatusCode::NotFound_404;
        response.set_content("文件路径无效", "text/plain; charset=utf-8");
        return;
    }
    if (!parseQueryRequest(request, response, {"requestId", "sessionId"})) {
        return;
    }
    const std::string requestId = request.get_param_value("requestId");
    const std::string sessionId = request.get_param_value("sessionId");

    //2.鉴权后取得文件服务信道
    std::string userId;
    if (!authenticateSession(requestId, sessionId, userId, response)) {
        return;
    }
    auto channel = _serviceChannels->getNode(_fileServiceName);
    if (!channel) {
        ERR("网关没有可用的文件服务节点: requestId={}, service={}", requestId, _fileServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "文件服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return;
    }

    //3.调用删除 RPC，禁止自动重试有副作用的操作
    fileRpc::FileService_Stub stub(channel.get());
    fileRpc::DeleteFileRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_session_id(sessionId);
    rpcRequest.set_user_id(userId);
    rpcRequest.set_file_id(fileId->second);
    fileRpc::DeleteFileResponse rpcResponse;
    brpc::Controller controller;
    controller.set_timeout_ms(FILE_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.DeleteFile(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "DeleteFile", response, "文件服务")) {
        return;
    }

    //4.成功描述沿用 API.md
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "删除成功";
    if (sendJsonResponse(response, responseJson)) {
        INF("网关文件接口完成: requestId={}, method=DeleteFile", requestId);
    }
}

void GatewayServiceImpl::previewExcel(const httplib::Request& request, httplib::Response& response) const {
    //1.解析请求结构和可选分页参数，分页取值范围交给文件业务层
    Json::Value requestJson;
    if (!parseJsonRequest(request, response, {"sessionId", "fileId"}, requestJson)) {
        return;
    }
    const std::string requestId = requestJson["requestId"].asString();
    for (const char* field : {"pageNumber", "pageSize"}) {
        if (requestJson.isMember(field) && (!requestJson[field].isIntegral() || !requestJson[field].isInt())) {
            sendErrorResponse(response, requestId, INVALID_REQUEST, std::string(field) + " 必须是 int32 整数",
                              httplib::StatusCode::BadRequest_400);
            return;
        }
    }
    const std::string sessionId = requestJson["sessionId"].asString();

    //2.鉴权后取得文件服务信道
    std::string userId;
    if (!authenticateSession(requestId, sessionId, userId, response)) {
        return;
    }
    auto channel = _serviceChannels->getNode(_fileServiceName);
    if (!channel) {
        ERR("网关没有可用的文件服务节点: requestId={}, service={}", requestId, _fileServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "文件服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return;
    }

    //3.调用分页预览 RPC，依赖尚未就绪的错误也按原码返回
    fileRpc::FileService_Stub stub(channel.get());
    fileRpc::PreviewExcelRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_session_id(sessionId);
    rpcRequest.set_user_id(userId);
    rpcRequest.set_file_id(requestJson["fileId"].asString());
    rpcRequest.set_page_number(requestJson.get("pageNumber", DEFAULT_PAGE_NUMBER).asInt());
    rpcRequest.set_page_size(requestJson.get("pageSize", DEFAULT_PAGE_SIZE).asInt());
    fileRpc::PreviewExcelResponse rpcResponse;
    brpc::Controller controller;
    controller.set_timeout_ms(FILE_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.PreviewExcel(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "PreviewExcel", response, "文件服务")) {
        return;
    }

    //4.逐表转换列名、分页字段和行数据，空集合明确返回 JSON 数组
    if (!rpcResponse.has_result() || rpcResponse.result().file_id().empty()
        || !rpcResponse.result().has_excel_data()) {
        ERR("文件服务成功响应缺少结果: requestId={}, method=PreviewExcel", requestId);
        sendErrorResponse(response, requestId, INTERNAL_ERROR, "文件服务响应无效",
                          httplib::StatusCode::InternalServerError_500);
        return;
    }
    const auto& preview = rpcResponse.result();
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    auto& result = responseJson["result"];
    result["fileId"] = preview.file_id();
    result["fileName"] = preview.file_name();
    result["fileSize"] = static_cast<Json::Int64>(preview.file_size());
    result["fileExt"] = preview.file_ext();
    Json::Value sheets(Json::arrayValue);
    for (const auto& sheet : preview.excel_data().sheets()) {
        Json::Value sheetJson(Json::objectValue);
        sheetJson["name"] = sheet.name();
        sheetJson["totalRows"] = sheet.total_rows();
        sheetJson["colCount"] = sheet.col_count();
        sheetJson["currentPage"] = sheet.current_page();
        sheetJson["totalPages"] = sheet.total_pages();
        sheetJson["pageSize"] = sheet.page_size();
        Json::Value columns(Json::arrayValue);
        for (const auto& column : sheet.columns()) {
            columns.append(column);
        }
        sheetJson["columns"] = std::move(columns);
        Json::Value data(Json::arrayValue);
        for (const auto& row : sheet.data()) {
            Json::Value cells(Json::arrayValue);
            for (const auto& cell : row.cells()) {
                cells.append(cell);
            }
            data.append(std::move(cells));
        }
        sheetJson["data"] = std::move(data);
        sheets.append(std::move(sheetJson));
    }
    result["excelData"]["sheets"] = std::move(sheets);
    if (sendJsonResponse(response, responseJson)) {
        INF("网关文件接口完成: requestId={}, method=PreviewExcel", requestId);
    }
}

void GatewayServiceImpl::getFileList(const httplib::Request& request, httplib::Response& response) const {
    //1.解析登录会话
    Json::Value requestJson;
    if (!parseJsonRequest(request, response, {"sessionId"}, requestJson)) {
        return;
    }
    const std::string requestId = requestJson["requestId"].asString();
    const std::string sessionId = requestJson["sessionId"].asString();

    //2.鉴权后取得文件服务信道
    std::string userId;
    if (!authenticateSession(requestId, sessionId, userId, response)) {
        return;
    }
    auto channel = _serviceChannels->getNode(_fileServiceName);
    if (!channel) {
        ERR("网关没有可用的文件服务节点: requestId={}, service={}", requestId, _fileServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "文件服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return;
    }

    //3.用户身份由鉴权结果填写，忽略客户端自报的 userId
    fileRpc::FileService_Stub stub(channel.get());
    fileRpc::GetFileListRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_session_id(sessionId);
    rpcRequest.set_user_id(userId);
    fileRpc::GetFileListResponse rpcResponse;
    brpc::Controller controller;
    controller.set_timeout_ms(FILE_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.GetFileList(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "GetFileList", response, "文件服务")) {
        return;
    }

    //4.逐项转换文件信息，无文件时返回空数组
    if (!rpcResponse.has_result()) {
        ERR("文件服务成功响应缺少结果: requestId={}, method=GetFileList", requestId);
        sendErrorResponse(response, requestId, INTERNAL_ERROR, "文件服务响应无效",
                          httplib::StatusCode::InternalServerError_500);
        return;
    }
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    Json::Value fileList(Json::arrayValue);
    for (const auto& file : rpcResponse.result().file_list()) {
        Json::Value fileJson(Json::objectValue);
        fileJson["fileId"] = file.file_id();
        fileJson["fileName"] = file.file_name();
        fileJson["fileSize"] = static_cast<Json::Int64>(file.file_size());
        fileJson["uploadTime"] = static_cast<Json::Int64>(file.upload_time());
        fileJson["chatSessionId"] = file.chat_session_id();
        fileList.append(std::move(fileJson));
    }
    responseJson["result"]["fileList"] = std::move(fileList);
    if (sendJsonResponse(response, responseJson)) {
        INF("网关文件接口完成: requestId={}, method=GetFileList", requestId);
    }
}

void GatewayServiceImpl::mapFileToChat(const httplib::Request& request, httplib::Response& response) const {
    //1.解析文件与聊天会话 ID，登录会话和聊天会话分别传递
    Json::Value requestJson;
    if (!parseJsonRequest(request, response, {"sessionId", "fileId", "chatSessionId"}, requestJson)) {
        return;
    }
    const std::string requestId = requestJson["requestId"].asString();
    const std::string sessionId = requestJson["sessionId"].asString();

    //2.鉴权后取得文件服务信道
    std::string userId;
    if (!authenticateSession(requestId, sessionId, userId, response)) {
        return;
    }
    const std::shared_ptr<brpc::Channel> channel = _serviceChannels->getNode(_fileServiceName);
    if (!channel) {
        ERR("网关没有可用的文件服务节点: requestId={}, service={}", requestId, _fileServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "文件服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return;
    }

    //3.用鉴权得到的用户 ID 查文件。普通详情接口也支持仅登记了元数据的文件，
    // 所以是否已经上传还需在绑定事务内根据文件行确认，不能仅凭文件大小推断。
    const std::string fileId = requestJson["fileId"].asString();
    const std::string chatSessionId = requestJson["chatSessionId"].asString();
    fileRpc::FileService_Stub fileStub(channel.get());
    fileRpc::GetFileInfoRequest infoRequest;
    infoRequest.set_request_id(requestId);
    infoRequest.set_session_id(sessionId);
    infoRequest.set_user_id(userId);
    infoRequest.set_file_id(fileId);
    fileRpc::GetFileInfoResponse infoResponse;
    brpc::Controller infoController;
    infoController.set_timeout_ms(FILE_RPC_TIMEOUT_MS);
    infoController.set_max_retry(0);
    fileStub.GetFileInfo(&infoController, &infoRequest, &infoResponse, nullptr);
    if (!checkRpcResponse(infoController, infoResponse, requestId, "GetFileInfo", response, "文件服务")) {
        return;
    }
    const fileRpc::FileDetail& file = infoResponse.result();
    if (file.file_id() != fileId || (file.file_ext() != ".xlsx" && file.file_ext() != ".db")) {
        sendErrorResponse(response, requestId, INTERNAL_ERROR, "文件服务返回的文件信息无效",
                          httplib::StatusCode::InternalServerError_500);
        return;
    }

    //4.先提交历史会话恢复和文件删除都依赖的 fileId。AI 拒绝或超时时不写文件表。
    const std::shared_ptr<brpc::Channel> aiChannel = _serviceChannels->getNode(_aiServiceName);
    if (!aiChannel) {
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "AI 服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return;
    }
    aiRpc::AIService_Stub aiStub(aiChannel.get());
    aiRpc::UpdateSessionFileRequest bindRequest;
    bindRequest.set_request_id(requestId);
    bindRequest.set_user_id(userId);
    bindRequest.set_file_id(fileId);
    bindRequest.set_chat_session_id(chatSessionId);
    aiRpc::UpdateSessionFileResponse bindResponse;
    brpc::Controller bindController;
    bindController.set_timeout_ms(AI_RPC_TIMEOUT_MS);
    bindController.set_max_retry(0);
    aiStub.UpdateSessionFile(&bindController, &bindRequest, &bindResponse, nullptr);
    if (!checkRpcResponse(bindController, bindResponse, requestId, "UpdateSessionFile", response, "AI 服务")) {
        return;
    }

    //5.只有 Excel 需要从文件列表跳转到最近关联的会话。最后一步失败时保留主关联，允许原请求重试。
    if (file.file_ext() == ".xlsx") {
        fileRpc::HandleFileChatSessionMapRequest mapRequest;
        mapRequest.set_request_id(requestId);
        mapRequest.set_session_id(sessionId);
        mapRequest.set_user_id(userId);
        mapRequest.set_file_id(fileId);
        mapRequest.set_chat_session_id(chatSessionId);
        fileRpc::HandleFileChatSessionMapResponse mapResponse;
        brpc::Controller mapController;
        mapController.set_timeout_ms(FILE_RPC_TIMEOUT_MS);
        mapController.set_max_retry(0);
        fileStub.HandleFileChatSessionMap(&mapController, &mapRequest, &mapResponse, nullptr);
        if (!checkRpcResponse(mapController, mapResponse, requestId, "HandleFileChatSessionMap", response, "文件服务")) {
            WRN("会话关联已保存，文件入口更新未确认: requestId={}, fileId={}, chatSessionId={}",
                requestId, fileId, chatSessionId);
            return;
        }
    }

    //6.所有必要步骤都完成才向前端返回成功。
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = static_cast<int>(chat2Data::ErrorCode::SUCCESS);
    responseJson["errorMsg"] = "";
    if (sendJsonResponse(response, responseJson)) {
        INF("网关文件关联完成: requestId={}, fileId={}, chatSessionId={}", requestId, fileId, chatSessionId);
    }
}

void GatewayServiceImpl::uploadSqlite(const httplib::Request& request, httplib::Response& response) const {
    //1.读取查询参数，正文直接作为 SQLite 文件内容
    if (!parseQueryRequest(request, response, {"requestId", "sessionId", "filename"})) {
        return;
    }
    const std::string requestId = request.get_param_value("requestId");
    const std::string sessionId = request.get_param_value("sessionId");

    //2.鉴权后取得文件服务信道
    std::string userId;
    if (!authenticateSession(requestId, sessionId, userId, response)) {
        return;
    }
    auto channel = _serviceChannels->getNode(_fileServiceName);
    if (!channel) {
        ERR("网关没有可用的文件服务节点: requestId={}, service={}", requestId, _fileServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "文件服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return;
    }

    //3.二进制内容使用 brpc 附件，协议只传文件名及身份
    fileRpc::FileService_Stub stub(channel.get());
    fileRpc::UploadSQLiteFileRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_session_id(sessionId);
    rpcRequest.set_user_id(userId);
    rpcRequest.set_filename(request.get_param_value("filename"));
    fileRpc::UploadSQLiteFileResponse rpcResponse;
    brpc::Controller controller;
    controller.set_timeout_ms(FILE_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    controller.request_attachment().append(request.body);
    stub.UploadSQLiteFile(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "UploadSQLiteFile", response, "文件服务")) {
        return;
    }

    //4.返回后端生成的文件 ID
    if (!rpcResponse.has_result() || rpcResponse.result().file_id().empty()) {
        ERR("文件服务成功响应缺少文件标识: requestId={}, method=UploadSQLiteFile", requestId);
        sendErrorResponse(response, requestId, INTERNAL_ERROR, "文件服务响应无效",
                          httplib::StatusCode::InternalServerError_500);
        return;
    }
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    responseJson["result"]["fileId"] = rpcResponse.result().file_id();
    if (sendJsonResponse(response, responseJson)) {
        INF("网关文件接口完成: requestId={}, method=UploadSQLiteFile", requestId);
    }
}

void GatewayServiceImpl::getSqliteFile(const httplib::Request& request, httplib::Response& response) const {
    //1.读取查询参数并鉴权
    if (!parseQueryRequest(request, response, {"requestId", "sessionId", "fileId"})) {
        return;
    }
    const std::string requestId = request.get_param_value("requestId");
    const std::string sessionId = request.get_param_value("sessionId");
    std::string userId;
    if (!authenticateSession(requestId, sessionId, userId, response)) {
        return;
    }

    //2.按现有协议调用 RPC，该请求不含 user_id，由文件服务使用 session_id 检查文件归属
    auto channel = _serviceChannels->getNode(_fileServiceName);
    if (!channel) {
        ERR("网关没有可用的文件服务节点: requestId={}, service={}", requestId, _fileServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "文件服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return;
    }
    fileRpc::FileService_Stub stub(channel.get());
    fileRpc::GetSQLiteFileRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_session_id(sessionId);
    rpcRequest.set_file_id(request.get_param_value("fileId"));
    fileRpc::GetSQLiteFileResponse rpcResponse;
    brpc::Controller controller;
    controller.set_timeout_ms(FILE_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.GetSQLiteFile(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "GetSQLiteFile", response, "文件服务")) {
        return;
    }

    //3.仅返回存储 ID，不在网关落盘或拼接本机路径
    if (!rpcResponse.has_result() || rpcResponse.result().fdfsfileid().empty()) {
        ERR("文件服务成功响应缺少文件标识: requestId={}, method=GetSQLiteFile", requestId);
        sendErrorResponse(response, requestId, INTERNAL_ERROR, "文件服务响应无效",
                          httplib::StatusCode::InternalServerError_500);
        return;
    }
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    responseJson["result"]["fdfsFileId"] = rpcResponse.result().fdfsfileid();
    if (sendJsonResponse(response, responseJson)) {
        INF("网关文件接口完成: requestId={}, method=GetSQLiteFile", requestId);
    }
}

void GatewayServiceImpl::getWorksheetDbTables(const httplib::Request& request, httplib::Response& response) const {
    //1.读取查询参数并鉴权
    if (!parseQueryRequest(request, response, {"requestId", "sessionId", "fileId"})) {
        return;
    }
    const std::string requestId = request.get_param_value("requestId");
    const std::string sessionId = request.get_param_value("sessionId");
    std::string userId;
    if (!authenticateSession(requestId, sessionId, userId, response)) {
        return;
    }

    //2.复用现有协议查询表名映射，不新增 user_id 字段
    auto channel = _serviceChannels->getNode(_fileServiceName);
    if (!channel) {
        ERR("网关没有可用的文件服务节点: requestId={}, service={}", requestId, _fileServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "文件服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return;
    }
    fileRpc::FileService_Stub stub(channel.get());
    fileRpc::GetWorksheetDBTablesRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_session_id(sessionId);
    rpcRequest.set_file_id(request.get_param_value("fileId"));
    fileRpc::GetWorksheetDBTablesResponse rpcResponse;
    brpc::Controller controller;
    controller.set_timeout_ms(FILE_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.GetWorksheetDBTables(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "GetWorksheetDBTables", response, "文件服务")) {
        return;
    }

    //3.保持空映射为 JSON 空数组
    if (!rpcResponse.has_result()) {
        ERR("文件服务成功响应缺少结果: requestId={}, method=GetWorksheetDBTables", requestId);
        sendErrorResponse(response, requestId, INTERNAL_ERROR, "文件服务响应无效",
                          httplib::StatusCode::InternalServerError_500);
        return;
    }
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    Json::Value tables(Json::arrayValue);
    for (const auto& table : rpcResponse.result().worksheet_dbtables()) {
        tables.append(table);
    }
    responseJson["result"]["worksheetDbTables"] = std::move(tables);
    if (sendJsonResponse(response, responseJson)) {
        INF("网关文件接口完成: requestId={}, method=GetWorksheetDBTables", requestId);
    }
}

std::shared_ptr<brpc::Channel> GatewayServiceImpl::getDatabaseChannel(const std::string& requestId,
    const std::string& sessionId, std::string& userId, httplib::Response& response) const {
    //1.先确认登录身份。即使网页同时提交了 userId，也只使用用户服务返回的值
    if (!authenticateSession(requestId, sessionId, userId, response)) {
        return nullptr;
    }

    //2.每次请求从当前在线节点中选择信道，避免一直持有已下线的数据库节点
    const std::shared_ptr<brpc::Channel> channel = _serviceChannels->getNode(_dbServiceName);
    if (!channel) {
        ERR("网关没有可用的数据库服务节点: requestId={}, service={}", requestId, _dbServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "数据库服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
    }
    return channel;
}

void GatewayServiceImpl::connectDatabase(const httplib::Request& request, httplib::Response& response) const {
    //1.按 type 选择唯一配置，检查 JSON 类型，避免把密码、端口或只读开关隐式转成其他类型
    Json::Value requestJson;
    if (!parseJsonRequest(request, response, {"sessionId"}, requestJson)) {
        return;
    }
    const std::string requestId = requestJson["requestId"].asString();
    const std::string sessionId = requestJson["sessionId"].asString();
    const Json::Value& input = requestJson["database"];
    if (!input.isObject() || !input["type"].isString()) {
        sendErrorResponse(response, requestId, INVALID_REQUEST, "缺少数据库类型", httplib::StatusCode::BadRequest_400);
        return;
    }
    const std::string type = input["type"].asString();
    dbRpc::DatabaseConfig config;
    if (type == "MySQL" && !input.isMember("SQLite")) {
        const Json::Value& mysql = input["MySQL"];
        if (!mysql.isObject() || !mysql["host"].isString() || !mysql["name"].isString()
            || !mysql["username"].isString() || !mysql["password"].isString()
            || !mysql["port"].isInt() || mysql["port"].type() == Json::realValue
            || (mysql.isMember("charset") && !mysql["charset"].isString())) {
            sendErrorResponse(response, requestId, INVALID_REQUEST, "MySQL 配置格式错误",
                              httplib::StatusCode::BadRequest_400);
            return;
        }
        config.set_type(dbRpc::DATABASE_TYPE_MYSQL);
        dbRpc::MySQLDatabaseConfig& target = *config.mutable_mysql_config();
        target.set_host(mysql["host"].asString());
        target.set_port(mysql["port"].asInt());
        target.set_name(mysql["name"].asString());
        target.set_username(mysql["username"].asString());
        target.set_password(mysql["password"].asString());
        target.set_charset(mysql.get("charset", "utf8mb4").asString());
    } else if (type == "SQLite" && !input.isMember("MySQL")) {
        const Json::Value& sqlite = input["SQLite"];
        if (!sqlite.isObject() || !sqlite["fileId"].isString()
            || (sqlite.isMember("readonly") && !sqlite["readonly"].isBool())) {
            sendErrorResponse(response, requestId, INVALID_REQUEST, "SQLite 配置格式错误",
                              httplib::StatusCode::BadRequest_400);
            return;
        }
        // 只传业务文件 ID，数据库服务会向文件服务核对归属并取得下载信息。
        config.set_type(dbRpc::DATABASE_TYPE_SQLITE);
        dbRpc::SQLiteDatabaseConfig& target = *config.mutable_sqlite_config();
        target.set_file_id(sqlite["fileId"].asString());
        target.set_readonly(sqlite.get("readonly", false).asBool());
    } else {
        sendErrorResponse(response, requestId, INVALID_REQUEST, "请提供一种匹配的 MySQL 或 SQLite 配置",
                          httplib::StatusCode::BadRequest_400);
        return;
    }

    //2.鉴权成功后转发登录会话，数据库服务据此确认新连接的所有者
    std::string userId;
    const std::shared_ptr<brpc::Channel> channel = getDatabaseChannel(requestId, sessionId, userId, response);
    if (!channel) {
        return;
    }
    dbRpc::DatabaseService_Stub stub(channel.get());
    dbRpc::ConnectDatabaseRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_session_id(sessionId);
    rpcRequest.set_user_id(userId);
    rpcRequest.mutable_database()->Swap(&config);
    // 超时后服务端可能已经建好连接，不自动重试，避免重复建连。
    dbRpc::ConnectDatabaseResponse rpcResponse;
    brpc::Controller controller;
    controller.set_timeout_ms(DB_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.ConnectDatabase(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "ConnectDatabase", response, "数据库服务")) {
        return;
    }

    //3.后续列出表和分页都需要连接 ID，空值不能当作连接成功
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    if (rpcResponse.result().connection_id().empty()) {
        sendErrorResponse(response, requestId, INTERNAL_ERROR, "数据库服务未返回连接 ID",
                          httplib::StatusCode::InternalServerError_500);
        return;
    }
    responseJson["result"]["connectionId"] = rpcResponse.result().connection_id();
    if (sendJsonResponse(response, responseJson)) {
        INF("网关数据库接口完成: requestId={}, method=ConnectDatabase", requestId);
    }
}

void GatewayServiceImpl::disconnectDatabase(const httplib::Request& request, httplib::Response& response) const {
    //1.网页只允许按连接 ID 断开，不转发文件服务内部清理使用的 fileId 和 userId
    Json::Value requestJson;
    if (!parseJsonRequest(request, response, {"sessionId", "connectionId"}, requestJson)) {
        return;
    }
    const std::string requestId = requestJson["requestId"].asString();
    const std::string sessionId = requestJson["sessionId"].asString();

    //2.鉴权成功后转发登录会话，数据库服务据此核对连接归属
    std::string userId;
    const std::shared_ptr<brpc::Channel> channel = getDatabaseChannel(requestId, sessionId, userId, response);
    if (!channel) {
        return;
    }
    dbRpc::DatabaseService_Stub stub(channel.get());
    dbRpc::DisconnectDatabaseRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_session_id(sessionId);
    rpcRequest.set_connection_id(requestJson["connectionId"].asString());
    dbRpc::DisconnectDatabaseResponse rpcResponse;
    brpc::Controller controller;
    controller.set_timeout_ms(DB_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.DisconnectDatabase(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "DisconnectDatabase", response, "数据库服务")) {
        return;
    }

    //3.连接关闭后只返回公共响应字段
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    if (sendJsonResponse(response, responseJson)) {
        INF("网关数据库接口完成: requestId={}, method=DisconnectDatabase", requestId);
    }
}

void GatewayServiceImpl::getDatabaseTables(const httplib::Request& request, httplib::Response& response) const {
    //1.表列表使用 GET 请求，每个查询参数只取一个值
    if (!parseQueryRequest(request, response, {"requestId", "sessionId", "dbConnectId"})) {
        return;
    }
    const std::string requestId = request.get_param_value("requestId");
    const std::string sessionId = request.get_param_value("sessionId");

    //2.鉴权成功后转发登录会话，数据库服务据此核对连接归属
    std::string userId;
    const std::shared_ptr<brpc::Channel> channel = getDatabaseChannel(requestId, sessionId, userId, response);
    if (!channel) {
        return;
    }
    dbRpc::DatabaseService_Stub stub(channel.get());
    dbRpc::ListTablesRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_session_id(sessionId);
    rpcRequest.set_db_connect_id(request.get_param_value("dbConnectId"));
    dbRpc::ListTablesResponse rpcResponse;
    brpc::Controller controller;
    controller.set_timeout_ms(DB_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.ListTables(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "ListTables", response, "数据库服务")) {
        return;
    }

    //3.空库时数据库服务可能不创建 result，仍需返回空数组让页面清空表列表
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    Json::Value tables(Json::arrayValue);
    for (const std::string& table : rpcResponse.result().tables()) {
        tables.append(table);
    }
    responseJson["result"]["tables"] = std::move(tables);
    if (sendJsonResponse(response, responseJson)) {
        INF("网关数据库接口完成: requestId={}, method=ListTables", requestId);
    }
}

void GatewayServiceImpl::getTableData(const httplib::Request& request, httplib::Response& response) const {
    //1.检查可选字段的类型，页码和每页条数的业务范围由数据库服务判断
    Json::Value requestJson;
    if (!parseJsonRequest(request, response, {"sessionId", "dbConnectId", "tableName"}, requestJson)) {
        return;
    }
    const std::string requestId = requestJson["requestId"].asString();
    const std::string sessionId = requestJson["sessionId"].asString();
    for (const char* field : {"pageNumber", "pageSize"}) {
        if (requestJson.isMember(field)
            && (!requestJson[field].isInt() || requestJson[field].type() == Json::realValue)) {
            sendErrorResponse(response, requestId, INVALID_REQUEST, std::string(field) + " 必须是 int32 整数",
                              httplib::StatusCode::BadRequest_400);
            return;
        }
    }
    if (requestJson.isMember("forceOriginal") && !requestJson["forceOriginal"].isBool()) {
        sendErrorResponse(response, requestId, INVALID_REQUEST, "forceOriginal 必须是布尔值",
                          httplib::StatusCode::BadRequest_400);
        return;
    }

    //2.鉴权成功后转发登录会话，数据库服务据此核对连接归属
    std::string userId;
    const std::shared_ptr<brpc::Channel> channel = getDatabaseChannel(requestId, sessionId, userId, response);
    if (!channel) {
        return;
    }
    dbRpc::DatabaseService_Stub stub(channel.get());
    dbRpc::GetTableDataRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_session_id(sessionId);
    rpcRequest.set_db_connect_id(requestJson["dbConnectId"].asString());
    rpcRequest.set_table_name(requestJson["tableName"].asString());
    // true 查原表，false 优先查当前用户的副表。网关不拼接副表名。
    rpcRequest.set_force_original(requestJson.get("forceOriginal", false).asBool());
    rpcRequest.set_page_number(requestJson.get("pageNumber", DEFAULT_PAGE_NUMBER).asInt());
    rpcRequest.set_page_size(requestJson.get("pageSize", DEFAULT_PAGE_SIZE).asInt());
    dbRpc::GetTableDataResponse rpcResponse;
    brpc::Controller controller;
    controller.set_timeout_ms(DB_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.GetTableData(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "GetTableData", response, "数据库服务")) {
        return;
    }

    //3.先确认分页结果完整。即使当前页没有行，也要保留表头和整张表的总行数
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    if (!rpcResponse.result().table_schema().has_table_data()) {
        sendErrorResponse(response, requestId, INTERNAL_ERROR, "数据库服务未返回表数据",
                          httplib::StatusCode::InternalServerError_500);
        return;
    }
    const dbRpc::TableSchemaInfo& schema = rpcResponse.result().table_schema();
    Json::Value& table = responseJson["result"]["tableSchema"];
    table["tableName"] = rpcRequest.table_name();
    Json::Value columns(Json::arrayValue);
    for (const dbRpc::ColumnInfo& column : schema.column_info()) {
        Json::Value item(Json::objectValue);
        item["name"] = column.name();
        item["type"] = column.type();
        columns.append(std::move(item));
    }
    table["columnInfo"] = std::move(columns);

    //4.页面按行数组和列下标展示单元格，逐行取出 RPC 的 cells，保留空字符串和原始列顺序
    const dbRpc::TableData& data = schema.table_data();
    Json::Value& page = table["tableData"];
    page["totalRows"] = data.total_rows();
    page["currentPage"] = data.current_page();
    page["totalPages"] = data.total_pages();
    page["pageSize"] = data.page_size();
    Json::Value rows(Json::arrayValue);
    for (const dbRpc::Row& row : data.rows()) {
        Json::Value cells(Json::arrayValue);
        for (const std::string& cell : row.cells()) {
            cells.append(cell);
        }
        rows.append(std::move(cells));
    }
    page["rows"] = std::move(rows);
    if (sendJsonResponse(response, responseJson)) {
        INF("网关数据库接口完成: requestId={}, method=GetTableData", requestId);
    }
}

void GatewayServiceImpl::getConnectionStatus(const httplib::Request& request, httplib::Response& response) const {
    //1.按连接查询当前用户能看到的副表，供页面判断是否显示修改结果
    Json::Value requestJson;
    if (!parseJsonRequest(request, response, {"sessionId", "dbConnectId"}, requestJson)) {
        return;
    }
    const std::string requestId = requestJson["requestId"].asString();
    const std::string sessionId = requestJson["sessionId"].asString();

    //2.鉴权成功后转发登录会话，数据库服务据此核对连接归属
    std::string userId;
    const std::shared_ptr<brpc::Channel> channel = getDatabaseChannel(requestId, sessionId, userId, response);
    if (!channel) {
        return;
    }
    dbRpc::DatabaseService_Stub stub(channel.get());
    dbRpc::GetConnTempTablesRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_session_id(sessionId);
    rpcRequest.set_db_connect_id(requestJson["dbConnectId"].asString());
    dbRpc::GetConnTempTablesResponse rpcResponse;
    brpc::Controller controller;
    controller.set_timeout_ms(DB_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.GetConnTempTables(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "GetConnTempTables", response, "数据库服务")) {
        return;
    }

    //3.该 RPC 直接返回副表列表和修改标志，网页需要把它们放进 result
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    Json::Value tables(Json::arrayValue);
    for (const std::string& table : rpcResponse.temp_tables()) {
        tables.append(table);
    }
    responseJson["result"]["tempTables"] = std::move(tables);
    responseJson["result"]["hasModifications"] = rpcResponse.has_temp_tables();
    if (sendJsonResponse(response, responseJson)) {
        INF("网关数据库接口完成: requestId={}, method=GetConnTempTables", requestId);
    }
}

std::shared_ptr<brpc::Channel> GatewayServiceImpl::getAIChannel(const std::string& requestId,
    const std::string& sessionId, std::string& userId, httplib::Response& response) const {
    //1.先向用户服务确认登录身份，失败时沿用鉴权接口写入的错误响应。
    if (!authenticateSession(requestId, sessionId, userId, response)) {
        return nullptr;
    }

    //2.从服务发现维护的节点中选取当前可用的信道。
    const std::shared_ptr<brpc::Channel> channel = _serviceChannels->getNode(_aiServiceName);
    if (!channel) {
        ERR("网关没有可用的 AI 服务节点: requestId={}, service={}", requestId, _aiServiceName);
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "AI 服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
    }
    return channel;
}

void GatewayServiceImpl::handleGetModels(const httplib::Request& request, httplib::Response& response) const {
    //1.校验登录态，模型列表无需传递用户 ID。
    Json::Value requestJson;
    if (!parseJsonRequest(request, response, {"sessionId"}, requestJson)) {
        return;
    }
    const std::string requestId = requestJson["requestId"].asString();
    std::string userId;
    const std::shared_ptr<brpc::Channel> channel = getAIChannel(
        requestId, requestJson["sessionId"].asString(), userId, response);
    if (!channel) {
        return;
    }

    //2.查询已初始化的模型，未通过鉴权的请求不会到达 AI 服务。
    aiRpc::AIService_Stub stub(channel.get());
    aiRpc::GetModelsRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    aiRpc::GetModelsResponse rpcResponse;
    brpc::Controller controller;
    controller.set_timeout_ms(AI_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.GetModels(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "GetModels", response, "AI 服务")) {
        return;
    }

    //3.将 SDK 模型名称和描述交给前端，空列表仍返回数组。
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    Json::Value models(Json::arrayValue);
    for (const aiRpc::ModelInfo& model : rpcResponse.result().models()) {
        Json::Value item(Json::objectValue);
        item["modelName"] = model.name();
        item["modelDesc"] = model.desc();
        models.append(std::move(item));
    }
    responseJson["result"]["modelList"] = std::move(models);
    if (sendJsonResponse(response, responseJson)) {
        INF("网关 AI 接口完成: requestId={}, method=GetModels", requestId);
    }
}

void GatewayServiceImpl::handleCreateChatSession(const httplib::Request& request, httplib::Response& response) const {
    //1.读取模型与场景。兼容只提交模型名称的 Excel 请求，连接信息保持原始 JSON 字符串。
    Json::Value requestJson;
    if (!parseJsonRequest(request, response, {"sessionId", "modelName"}, requestJson)) {
        return;
    }
    const std::string requestId = requestJson["requestId"].asString();
    for (const char* field : {"sessionType", "dbConnectionInfo", "title"}) {
        if (requestJson.isMember(field) && !requestJson[field].isString()) {
            sendErrorResponse(response, requestId, INVALID_REQUEST, std::string(field) + " 必须是字符串",
                              httplib::StatusCode::BadRequest_400);
            return;
        }
    }
    std::string userId;
    const std::shared_ptr<brpc::Channel> channel = getAIChannel(
        requestId, requestJson["sessionId"].asString(), userId, response);
    if (!channel) {
        return;
    }

    //2.用鉴权结果创建会话，关闭自动重试，避免超时后重复创建。
    aiRpc::AIService_Stub stub(channel.get());
    aiRpc::CreateChatSessionRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_user_id(userId);
    // 标题由首条用户消息确定，创建协议没有 title 字段。
    rpcRequest.set_model(requestJson["modelName"].asString());
    rpcRequest.set_session_type(requestJson.get("sessionType", "excel").asString());
    rpcRequest.set_db_connection_info(requestJson.get("dbConnectionInfo", "").asString());
    aiRpc::CreateChatSessionResponse rpcResponse;
    brpc::Controller controller;
    controller.set_timeout_ms(AI_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.CreateSession(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "CreateSession", response, "AI 服务")) {
        return;
    }

    //3.取出嵌套的会话结果。缺少聊天 ID 时前端无法绑定文件，不能返回成功。
    const aiRpc::CreateChatSessionData& session = rpcResponse.result().session();
    if (session.chat_session_id().empty() || session.model().empty()) {
        ERR("AI 服务创建响应缺少会话或模型: requestId={}", requestId);
        sendErrorResponse(response, requestId, INTERNAL_ERROR, "AI 服务响应无效",
                          httplib::StatusCode::InternalServerError_500);
        return;
    }
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    responseJson["result"]["chatSessionId"] = session.chat_session_id();
    responseJson["result"]["modelName"] = session.model();
    if (sendJsonResponse(response, responseJson)) {
        INF("网关 AI 接口完成: requestId={}, method=CreateSession", requestId);
    }
}

void GatewayServiceImpl::handleGetChatSessionLists(const httplib::Request& request, httplib::Response& response) const {
    //1.只用登录会话确定列表归属，忽略客户端自行填写的 userId。
    Json::Value requestJson;
    if (!parseJsonRequest(request, response, {"sessionId"}, requestJson)) {
        return;
    }
    const std::string requestId = requestJson["requestId"].asString();
    std::string userId;
    const std::shared_ptr<brpc::Channel> channel = getAIChannel(
        requestId, requestJson["sessionId"].asString(), userId, response);
    if (!channel) {
        return;
    }

    //2.按用户 ID 查询全部会话，无需客户端传入聊天会话 ID。
    aiRpc::AIService_Stub stub(channel.get());
    aiRpc::GetSessionsRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_user_id(userId);
    aiRpc::GetSessionsResponse rpcResponse;
    brpc::Controller controller;
    controller.set_timeout_ms(AI_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.GetSessions(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "GetSessions", response, "AI 服务")) {
        return;
    }

    //3.按服务端的活跃时间顺序返回摘要。连接信息可能含密码，仅在查看本人历史时返回。
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    Json::Value sessions(Json::arrayValue);
    for (const aiRpc::SessionInfo& session : rpcResponse.result().sessioninfo()) {
        Json::Value item(Json::objectValue);
        item["chatSessionId"] = session.id();
        item["modelName"] = session.model();
        item["title"] = session.title();
        item["createdAt"] = static_cast<Json::Int64>(session.created_at());
        item["updatedAt"] = static_cast<Json::Int64>(session.updated_at());
        item["messageCount"] = session.message_count();
        item["firstUserMessageContent"] = session.first_user_message_content();
        item["sessionType"] = session.session_type();
        sessions.append(std::move(item));
    }
    responseJson["result"]["chatSessionLists"] = std::move(sessions);
    if (sendJsonResponse(response, responseJson)) {
        INF("网关 AI 接口完成: requestId={}, method=GetSessions", requestId);
    }
}

void GatewayServiceImpl::handleGetHistory(const httplib::Request& request, httplib::Response& response) const {
    //1.登录会话用于鉴权，聊天会话用于定位历史记录。
    Json::Value requestJson;
    if (!parseJsonRequest(request, response, {"sessionId", "chatSessionId"}, requestJson)) {
        return;
    }
    const std::string requestId = requestJson["requestId"].asString();
    std::string userId;
    const std::shared_ptr<brpc::Channel> channel = getAIChannel(
        requestId, requestJson["sessionId"].asString(), userId, response);
    if (!channel) {
        return;
    }

    //2.由 AI 服务核对聊天会话归属后读取 SDK 消息。
    aiRpc::AIService_Stub stub(channel.get());
    aiRpc::GetSessionHistoryRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_user_id(userId);
    rpcRequest.set_chat_session_id(requestJson["chatSessionId"].asString());
    aiRpc::GetSessionHistoryResponse rpcResponse;
    brpc::Controller controller;
    controller.set_timeout_ms(AI_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.GetSessionHistory(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "GetSessionHistory", response, "AI 服务")) {
        return;
    }

    //3.保留消息顺序和秒级时间戳，附上恢复 Excel 预览或数据库连接所需的信息。
    const aiRpc::GetSessionHistoryResult& history = rpcResponse.result();
    if (history.session_type().empty()) {
        ERR("AI 服务历史响应缺少会话类型: requestId={}", requestId);
        sendErrorResponse(response, requestId, INTERNAL_ERROR, "AI 服务响应无效",
                          httplib::StatusCode::InternalServerError_500);
        return;
    }
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    Json::Value messages(Json::arrayValue);
    for (const aiRpc::HistoryMessage& message : history.messages()) {
        Json::Value item(Json::objectValue);
        item["id"] = message.id();
        item["role"] = message.role();
        item["content"] = message.content();
        item["timestamp"] = static_cast<Json::Int64>(message.timestamp());
        messages.append(std::move(item));
    }
    Json::Value& result = responseJson["result"];
    result["messageList"] = std::move(messages);
    result["sessionType"] = history.session_type();
    if (!history.file_id().empty()) {
        result["fileId"] = history.file_id();
    }
    if (history.session_type() == "database") {
        result["dbConnectionInfo"] = history.db_connection_info();
    }
    // 禁止中间缓存保存消息和重连凭据。
    response.set_header("Cache-Control", "no-store");
    if (sendJsonResponse(response, responseJson)) {
        INF("网关 AI 接口完成: requestId={}, method=GetSessionHistory", requestId);
    }
}

void GatewayServiceImpl::handleDeleteChatSession(const httplib::Request& request, httplib::Response& response) const {
    //1.读取要删除的聊天会话 ID，登录会话本身保持有效。
    Json::Value requestJson;
    if (!parseJsonRequest(request, response, {"sessionId", "chatSessionId"}, requestJson)) {
        return;
    }
    const std::string requestId = requestJson["requestId"].asString();
    std::string userId;
    const std::shared_ptr<brpc::Channel> channel = getAIChannel(
        requestId, requestJson["sessionId"].asString(), userId, response);
    if (!channel) {
        return;
    }

    //2.由 AI 服务核对归属并清理消息，超时后不自动重试删除。
    aiRpc::AIService_Stub stub(channel.get());
    aiRpc::DeleteSessionRequest rpcRequest;
    rpcRequest.set_request_id(requestId);
    rpcRequest.set_user_id(userId);
    rpcRequest.set_chat_session_id(requestJson["chatSessionId"].asString());
    aiRpc::DeleteSessionResponse rpcResponse;
    brpc::Controller controller;
    controller.set_timeout_ms(AI_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.DeleteSession(&controller, &rpcRequest, &rpcResponse, nullptr);
    if (!checkRpcResponse(controller, rpcResponse, requestId, "DeleteSession", response, "AI 服务")) {
        return;
    }

    //3.删除成功只返回公共字段。
    Json::Value responseJson(Json::objectValue);
    responseJson["requestId"] = requestId;
    responseJson["errorCode"] = rpcResponse.error_code();
    responseJson["errorMsg"] = "";
    if (sendJsonResponse(response, responseJson)) {
        INF("网关 AI 接口完成: requestId={}, method=DeleteSession", requestId);
    }
}

void GatewayServiceImpl::sendStreamMessage(const httplib::Request& request, httplib::Response& response) const {
    //1.只检查网页请求的字段类型。聊天会话归属、文件绑定和消息内容交给 AI 服务核对。
    Json::Value input;
    if (!parseJsonRequest(request, response, {"sessionId", "chatSessionId", "chatType", "message"}, input)) {
        return;
    }
    const std::string requestId = input["requestId"].asString();
    for (const char* field : {"fileId", "dbConnectId", "tableName"}) {
        if (input.isMember(field) && !input[field].isString()) {
            sendErrorResponse(response, requestId, INVALID_REQUEST, std::string(field) + " 必须是字符串",
                              httplib::StatusCode::BadRequest_400);
            return;
        }
    }
    // dbType 按协议枚举传递，兼容网页使用的 MySQL、SQLite 名称。
    aiRpc::DataType type = aiRpc::EXCEL;
    if (input.isMember("dbType")) {
        const Json::Value& value = input["dbType"];
        if (value.isInt() && aiRpc::DataType_IsValid(value.asInt())) {
            type = static_cast<aiRpc::DataType>(value.asInt());
        } else if (value == "MySQL" || value == "MYSQL" || value == "mysql") {
            type = aiRpc::MYSQL;
        } else if (value == "SQLite" || value == "SQLITE" || value == "sqlite") {
            type = aiRpc::SQLITE;
        } else if (value != "EXCEL" && value != "excel") {
            sendErrorResponse(response, requestId, INVALID_REQUEST, "dbType 无效", httplib::StatusCode::BadRequest_400);
            return;
        }
    }

    //2.用户身份只取自登录会话。旧版网页只传 databaseName，不能根据库名猜测数据库类型。
    const std::string sessionId = input["sessionId"].asString();
    std::string userId;
    if (input["chatType"] == "database" && !input.isMember("dbType")) {
        const std::shared_ptr<brpc::Channel> channel = getAIChannel(requestId, sessionId, userId, response);
        if (!channel) {
            return;
        }
        // 只有 SQLite 数据库会话绑定文件。历史消息和重连密码不进入发送请求。
        aiRpc::AIService_Stub stub(channel.get());
        aiRpc::GetSessionHistoryRequest query;
        query.set_request_id(requestId);
        query.set_user_id(userId);
        query.set_chat_session_id(input["chatSessionId"].asString());
        aiRpc::GetSessionHistoryResponse history;
        brpc::Controller controller;
        controller.set_timeout_ms(AI_RPC_TIMEOUT_MS);
        controller.set_max_retry(0);
        stub.GetSessionHistory(&controller, &query, &history, nullptr);
        if (!checkRpcResponse(controller, history, requestId, "GetSessionHistory", response, "AI 服务")) {
            return;
        }
        type = history.result().file_id().empty() ? aiRpc::MYSQL : aiRpc::SQLITE;
    } else if (!authenticateSession(requestId, sessionId, userId, response)) {
        return;
    }

    //3.鉴权完成后开启 SSE。回调在路由方法返回后执行，按值保留所需数据和服务发现对象。
    response.status = httplib::StatusCode::OK_200;
    response.set_header("Cache-Control", "no-cache");
    response.set_header("X-Accel-Buffering", "no");
    httplib::ContentProviderWithoutLength handleAiChat =
        [channels = _serviceChannels, service = _aiServiceName, input = std::move(input), requestId, userId, type]
        (std::size_t, httplib::DataSink& sink) {
        //4.按 SendMessageRequest 的字段组织 JSON，避免把客户端伪造的 userId 或额外配置转发给 AI。
        Json::Value message(Json::objectValue);
        message["request_id"] = requestId;
        message["session_id"] = input["sessionId"];
        message["user_id"] = userId;
        message["chat_session_id"] = input["chatSessionId"];
        message["chat_type"] = input["chatType"];
        message["message"] = input["message"];
        message["file_id"] = input.get("fileId", "");
        message["db_type"] = static_cast<int>(type);
        message["db_connect_id"] = input.get("dbConnectId", "");
        message["table_name"] = input.get("tableName", "");
        httplib::Request upstream;
        upstream.method = "POST";
        upstream.path = "/chat2Data.AiService.AIService/SendMessage";
        upstream.set_header("Content-Type", "application/json");
        upstream.set_header("Accept", "text/event-stream");
        upstream.set_header("Accept-Encoding", "identity");
        if (!bitejson::serialize(message, &upstream.body)) {
            return sendStreamError(sink, requestId, "消息请求序列化失败");
        }

        //5.只向一个在线节点发送一次。重发可能导致 SQL 或邮件被重复执行。
        const std::optional<std::string> address = channels->getNodeAddr(service);
        if (!address) {
            return sendStreamError(sink, requestId, "AI 服务不可用");
        }
        httplib::Client client(*address);
        client.set_connection_timeout(AI_CONNECT_SECONDS, 0);
        client.set_read_timeout(AI_READ_SECONDS, 0);
        client.set_write_timeout(AI_WRITE_SECONDS, 0);
        client.set_compress(false);
        client.set_tcp_nodelay(true);

        //6.brpc 的业务拒绝也可能返回 HTTP 200，按响应类型区分 SSE 和普通错误 JSON。
        bool streaming = false;  // 只有收到成功的 SSE 响应头才允许直接转发正文。
        bool writable = true;  // 浏览器断开后终止上游读取，不再尝试写入错误事件。
        std::string errorBody;
        upstream.response_handler = [&](const httplib::Response& headers) {
            const std::string contentType = headers.get_header_value("Content-Type");
            streaming = headers.status == httplib::StatusCode::OK_200
                && contentType.find("text/event-stream") == 0;
            return streaming || contentType.find("application/json") == 0;
        };
        upstream.content_receiver = [&](const char* data, std::size_t size, std::size_t, std::size_t) {
            if (!streaming) {
                errorBody.append(data, size);
                return true;
            }
            // 一个网络块可以包含半个或多个事件。按字节转发，保留换行、空格及上游唯一的结束标记。
            writable = sink.write(data, size);
            return writable;
        };

        //7.网关已经发出响应头，后续失败只能通过 SSE 通知前端。
        const httplib::Result result = client.send(upstream);
        if (!writable) {
            WRN("客户端停止接收 AI 消息: requestId={}", requestId);
            return false;
        }
        if (!result) {
            ERR("网关转发 AI 消息失败: requestId={}, reason={}", requestId, httplib::to_string(result.error()));
            // 收到半条事件时连接也可能中断。先补空行，让客户端能单独识别后面的错误事件。
            if (streaming && !sink.write("\n\n", 2)) {
                return false;
            }
            return sendStreamError(sink, requestId, "AI 服务连接失败或响应中断");
        }
        if (!streaming) {
            Json::Value error;
            std::string reason;
            if (bitejson::unserialize(errorBody, &error, &reason) && error.isObject()
                && error["error_msg"].isString() && !error["error_msg"].asString().empty()) {
                return sendStreamError(sink, requestId, error["error_msg"].asString());
            }
            return sendStreamError(sink, requestId, "AI 服务响应无效");
        }
        sink.done();
        INF("网关 AI 消息转发结束: requestId={}", requestId);
        return true;
    };
    response.set_chunked_content_provider("text/event-stream", std::move(handleAiChat));
}

}  // namespace GatewayService
