#include <array>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstring>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <utility>

#include <unistd.h>

#include <bite_scaffold/json_util.h>
#include <bite_scaffold/log.h>
#include <bite_scaffold/rpc.h>
#include <brpc/controller.h>
#include <httplib.h>

#include "errorHandler.h"
#include "gatewayServiceImpl.h"
#include "userService.pb.h"

namespace GatewayService {
namespace {

// HTTP 层自有错误沿用 API.md 的 400/500/503；用户 RPC 业务错误码原样返回，二者不推导 HTTP 状态。
static constexpr int INVALID_REQUEST = 400;
static constexpr int INTERNAL_ERROR = 500;
static constexpr int SERVICE_UNAVAILABLE = 503;
static constexpr int USER_RPC_TIMEOUT_MS = 5000;
namespace userRpc = chat2Data::userService;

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
    //1.只处理 HTTP JSON 结构；密码长度、邮箱格式和业务字段空值继续由用户业务层校验
    std::string parseError;
    if (!bitejson::unserialize(request.body, &requestJson, &parseError) || !requestJson.isObject()) {
        // 解析器错误可能引用请求正文，日志不记录 parseError，避免暴露密码或验证码。
        WRN("网关用户请求不是有效 JSON 对象: path={}", request.path);
        sendErrorResponse(response, "", INVALID_REQUEST, "请求体必须是 JSON 对象",
                          httplib::StatusCode::BadRequest_400);
        return false;
    }
    const std::string requestId = requestJson["requestId"].isString()
        ? requestJson["requestId"].asString() : "";
    if (requestId.empty()) {
        WRN("网关用户请求缺少字符串请求 ID: path={}", request.path);
        sendErrorResponse(response, "", INVALID_REQUEST, "requestId 必须是非空字符串",
                          httplib::StatusCode::BadRequest_400);
        return false;
    }
    //2.必填字段必须存在且类型正确，不用 asString 隐式转换数字、布尔或 null
    for (const char* field : fields) {
        if (!requestJson[field].isString()) {
            WRN("网关用户请求字段类型错误: requestId={}, field={}", requestId, field);
            sendErrorResponse(response, requestId, INVALID_REQUEST, std::string(field) + " 必须是字符串",
                              httplib::StatusCode::BadRequest_400);
            return false;
        }
    }
    return true;
}

template <typename RpcResponse>
bool checkRpcResponse(const brpc::Controller& controller, const RpcResponse& rpcResponse,
                      const std::string& requestId, const char* method, httplib::Response& response) {
    //1.通信失败不读取 Proto 默认成功码，也不将 RPC 错误直接当作 HTTP 状态码
    if (controller.Failed()) {
        ERR("网关用户 RPC 通信失败: requestId={}, method={}, rpcError={}",
            requestId, method, controller.ErrorCode());
        sendErrorResponse(response, requestId, SERVICE_UNAVAILABLE, "用户服务不可用",
                          httplib::StatusCode::ServiceUnavailable_503);
        return false;
    }
    //2.业务失败保持原始错误码和错误描述，HTTP 响应沿用入口请求 ID
    if (rpcResponse.error_code() != static_cast<int>(chat2Data::ErrorCode::SUCCESS)) {
        WRN("网关用户 RPC 业务失败: requestId={}, method={}, errorCode={}",
            requestId, method, rpcResponse.error_code());
        sendErrorResponse(response, requestId, rpcResponse.error_code(), rpcResponse.error_msg());
        return false;
    }
    return true;
}


void rejectUnimplemented(const httplib::Request& request, httplib::Response& response) {
    // 当前未接入后端的路由统一返回 HTTP 501；只记录方法和路径，不把未执行的业务伪装为成功。
    WRN("网关业务接口尚未实现: {} {}", request.method, request.path);
    response.status = httplib::StatusCode::NotImplemented_501;
    response.set_content("接口尚未实现", "text/plain; charset=utf-8");
}

}  // namespace

// 两个 shared_ptr 按值接收后移入成员，接口对象与构建器共享组件的所有权，避免额外增加引用计数。
GatewayServiceImpl::GatewayServiceImpl(std::shared_ptr<biterpc::SvcChannels> serviceChannels,
                                       std::shared_ptr<bitesvc::SvcWatcher> serviceWatcher,
                                       const std::string& userServiceName)
    : _serviceChannels(std::move(serviceChannels)),
      _serviceWatcher(std::move(serviceWatcher)),
      _userServiceName(userServiceName),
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

    // 文件服务接口（9 个）。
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
        getModelList(request, response);
    });
    server.Post("/api/ai/session/create", [this](const httplib::Request& request, httplib::Response& response) {
        createChatSession(request, response);
    });
    server.Post("/api/ai/chatSessionLists", [this](const httplib::Request& request, httplib::Response& response) {
        getChatSessionList(request, response);
    });
    server.Post("/api/ai/history", [this](const httplib::Request& request, httplib::Response& response) {
        getHistory(request, response);
    });
    server.Post("/api/ai/delete", [this](const httplib::Request& request, httplib::Response& response) {
        deleteChatSession(request, response);
    });
    server.Post("/api/ai/sendStreamMessage", [this](const httplib::Request& request, httplib::Response& response) {
        sendStreamMessage(request, response);
    });
    INF("{}", "网关 30 条 HTTP 路由绑定完成");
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

void GatewayServiceImpl::uploadFileInfo(const httplib::Request& request, httplib::Response& response) const {
    rejectUnimplemented(request, response);
}

void GatewayServiceImpl::getFileInfo(const httplib::Request& request, httplib::Response& response) const {
    rejectUnimplemented(request, response);
}

void GatewayServiceImpl::uploadFile(const httplib::Request& request, httplib::Response& response) const {
    rejectUnimplemented(request, response);
}

void GatewayServiceImpl::downloadFile(const httplib::Request& request, httplib::Response& response) const {
    rejectUnimplemented(request, response);
}

void GatewayServiceImpl::deleteFile(const httplib::Request& request, httplib::Response& response) const {
    // httplib 的命名参数也可能捕获空串；API 中的 {fileId} 必须对应一个非空路径段。
    const auto fileId = request.path_params.find("fileId");
    if (fileId == request.path_params.end() || fileId->second.empty()) {
        WRN("删除文件接口缺少路径参数: {} {}", request.method, request.path);
        response.status = httplib::StatusCode::NotFound_404;
        response.set_content("文件路径无效", "text/plain; charset=utf-8");
        return;
    }
    rejectUnimplemented(request, response);
}

void GatewayServiceImpl::previewExcel(const httplib::Request& request, httplib::Response& response) const {
    rejectUnimplemented(request, response);
}

void GatewayServiceImpl::getFileList(const httplib::Request& request, httplib::Response& response) const {
    rejectUnimplemented(request, response);
}

void GatewayServiceImpl::mapFileToChat(const httplib::Request& request, httplib::Response& response) const {
    rejectUnimplemented(request, response);
}

void GatewayServiceImpl::uploadSqlite(const httplib::Request& request, httplib::Response& response) const {
    rejectUnimplemented(request, response);
}

void GatewayServiceImpl::connectDatabase(const httplib::Request& request, httplib::Response& response) const {
    rejectUnimplemented(request, response);
}

void GatewayServiceImpl::disconnectDatabase(const httplib::Request& request, httplib::Response& response) const {
    rejectUnimplemented(request, response);
}

void GatewayServiceImpl::getDatabaseTables(const httplib::Request& request, httplib::Response& response) const {
    rejectUnimplemented(request, response);
}

void GatewayServiceImpl::getTableData(const httplib::Request& request, httplib::Response& response) const {
    rejectUnimplemented(request, response);
}

void GatewayServiceImpl::getConnectionStatus(const httplib::Request& request, httplib::Response& response) const {
    rejectUnimplemented(request, response);
}

void GatewayServiceImpl::getModelList(const httplib::Request& request, httplib::Response& response) const {
    rejectUnimplemented(request, response);
}

void GatewayServiceImpl::createChatSession(const httplib::Request& request, httplib::Response& response) const {
    rejectUnimplemented(request, response);
}

void GatewayServiceImpl::getChatSessionList(const httplib::Request& request, httplib::Response& response) const {
    rejectUnimplemented(request, response);
}

void GatewayServiceImpl::getHistory(const httplib::Request& request, httplib::Response& response) const {
    rejectUnimplemented(request, response);
}

void GatewayServiceImpl::deleteChatSession(const httplib::Request& request, httplib::Response& response) const {
    rejectUnimplemented(request, response);
}

void GatewayServiceImpl::sendStreamMessage(const httplib::Request& request, httplib::Response& response) const {
    rejectUnimplemented(request, response);
}

}  // namespace GatewayService
