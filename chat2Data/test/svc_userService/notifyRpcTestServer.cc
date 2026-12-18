#include <stdexcept>

#include <bite_scaffold/rpc.h>
#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gflags/gflags.h>

#include "notifyRpcTestServer.h"

namespace userService {
namespace test {

NotifyRpcTestServer::NotifyRpcTestServer() : _server(new brpc::Server()) {
#if defined(__SANITIZE_ADDRESS__)
    // 沿用用户服务器测试的配置，让 ASan 在 pthread 栈上检查 RPC 处理函数。
    gflags::SetCommandLineOption("usercode_in_pthread", "true");
#endif
    //1.测试服务只在本机监听，BRPC 借用当前对象，析构时先结束所有请求
    if (_server->AddService(this, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        throw std::runtime_error("绑定通知 RPC 测试服务失败");
    }
    brpc::ServerOptions options(_server->options());
    options.has_builtin_services = false;
    options.num_threads = 0;
    if (_server->Start("127.0.0.1:0", &options) != 0) {
        throw std::runtime_error("启动通知 RPC 测试服务失败");
    }
}

NotifyRpcTestServer::~NotifyRpcTestServer() {
    _server->Stop(0);
    _server->Join();
}

std::shared_ptr<NotifyRpcTestServer> NotifyRpcTestServer::instance() {
    static const std::shared_ptr<NotifyRpcTestServer> SERVER = std::make_shared<NotifyRpcTestServer>();
    return SERVER;
}

std::shared_ptr<biterpc::SvcChannels> NotifyRpcTestServer::channels(const std::string& serviceName) const {
    auto channels = std::make_shared<biterpc::SvcChannels>();
    channels->setWatch(serviceName);
    channels->addNode(serviceName, "127.0.0.1:" + std::to_string(_server->listen_address().port));
    return channels;
}

void NotifyRpcTestServer::reset() {
    std::lock_guard<std::mutex> lock(_mutex);
    _requests.clear();
    _responseCode = chat2Data::ErrorCode::SUCCESS;
    _failRpc = false;
}

void NotifyRpcTestServer::setResponse(chat2Data::ErrorCode code, bool failRpc) {
    std::lock_guard<std::mutex> lock(_mutex);
    _responseCode = code;
    _failRpc = failRpc;
}

std::vector<chat2Data::notifyService::SendVerifyCodeRequest> NotifyRpcTestServer::requests() {
    std::lock_guard<std::mutex> lock(_mutex);
    return _requests;
}

void NotifyRpcTestServer::SendVerifyCode(google::protobuf::RpcController* controller,
                                        const chat2Data::notifyService::SendVerifyCodeRequest* request,
                                        chat2Data::notifyService::SendVerifyCodeResponse* response,
                                        google::protobuf::Closure* done) {
    brpc::ClosureGuard doneGuard(done);
    //1.先记录请求，再模拟接收或故障；所有用例都不连接真实邮箱
    std::lock_guard<std::mutex> lock(_mutex);
    _requests.push_back(*request);
    if (_failRpc) {
        controller->SetFailed("测试通知 RPC 传输失败");
        return;
    }
    response->set_request_id(request->request_id());
    response->set_error_code(static_cast<int>(_responseCode));
    if (_responseCode != chat2Data::ErrorCode::SUCCESS) {
        response->set_error_msg(chat2Data::error2String(_responseCode));
    }
}

}  // namespace test
}  // namespace userService
