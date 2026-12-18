#pragma once

#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "errorHandler.h"
#include "notifyService.pb.h"

namespace biterpc { class SvcChannels; }
namespace brpc { class Server; }

namespace userService {
namespace test {

/** @brief 本机通知 RPC 测试服务，仅记录请求并模拟接收结果，不连接 SMTP。 */
class NotifyRpcTestServer : public chat2Data::notifyService::NotifyService {
public:
    /** @brief 在系统分配的本机端口启动 BRPC，启动失败抛出 std::runtime_error。 */
    NotifyRpcTestServer();
    /** @brief 停止并等待所有测试请求结束，再释放请求记录。 */
    ~NotifyRpcTestServer() override;

    /** @brief 每个测试进程共享一份服务，避免为每条业务用例重复启动 RPC。 */
    static std::shared_ptr<NotifyRpcTestServer> instance();
    /** @brief 构造只指向本机测试服务的信道管理器，支持验证自定义服务名。 */
    std::shared_ptr<biterpc::SvcChannels> channels(const std::string& serviceName = "NotifyService") const;
    /** @brief 清空请求并恢复成功响应，须在用例没有在途请求时调用。 */
    void reset();
    /** @brief 设置后续请求返回的业务错误或 RPC 传输错误。 */
    void setResponse(chat2Data::ErrorCode code, bool failRpc = false);
    /** @brief 返回已接收请求的副本，覆盖并发生成验证码的调用。 */
    std::vector<chat2Data::notifyService::SendVerifyCodeRequest> requests();

    /** @brief 记录邮箱、验证码和关联 ID，并完成测试设定的响应。 */
    void SendVerifyCode(google::protobuf::RpcController* controller,
                        const chat2Data::notifyService::SendVerifyCodeRequest* request,
                        chat2Data::notifyService::SendVerifyCodeResponse* response,
                        google::protobuf::Closure* done) override;

private:
    std::mutex _mutex;  // 保护请求记录和响应设置。
    std::vector<chat2Data::notifyService::SendVerifyCodeRequest> _requests;  // 本用例收到的内部 RPC 请求。
    chat2Data::ErrorCode _responseCode = chat2Data::ErrorCode::SUCCESS;  // 后续请求的业务结果。
    bool _failRpc = false;  // 是否模拟 controller.Failed()。
    std::unique_ptr<brpc::Server> _server;  // 最先停止并释放，BRPC 仅借用当前接口对象。
};

}  // namespace test
}  // namespace userService
