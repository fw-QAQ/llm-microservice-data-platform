#pragma once

#include <memory>

#include "notifyService.pb.h"

namespace notifyService {

class NotifyBusiness;

class NotifyServiceImpl : public chat2Data::notifyService::NotifyService {
public:
    /** @brief 保存非空业务对象；空指针抛出 NOTIFY_INVALID_ARGUMENT，不搭建 RPC 服务器。 */
    explicit NotifyServiceImpl(std::shared_ptr<NotifyBusiness> business);
    /** @brief 在全部在途 RPC 结束后释放业务引用。 */
    ~NotifyServiceImpl() override;

    // 以下指针仅按 Proto/brpc 固定签名借用，不持有或释放；请求、响应由框架保证非空。
    // request_id 原样回显；done 允许为空，由 ClosureGuard 在所有路径上完成一次。
    // 邮件字段原样交给业务接口入队，不重复校验；成功时 error_msg 为空，异常转成业务错误码。

    /** @brief 解析验证码请求并提交任务；未知异常返回 NOTIFY_BUSINESS_ERROR。 */
    void SendVerifyCode(google::protobuf::RpcController* controller,
                        const chat2Data::notifyService::SendVerifyCodeRequest* request,
                        chat2Data::notifyService::SendVerifyCodeResponse* response,
                        google::protobuf::Closure* done) override;
    /** @brief 解析普通 HTML 邮件请求并提交任务；未知异常返回 NOTIFY_BUSINESS_ERROR。 */
    void SendEmail(google::protobuf::RpcController* controller,
                   const chat2Data::notifyService::SendEmailRequest* request,
                   chat2Data::notifyService::SendEmailResponse* response,
                   google::protobuf::Closure* done) override;

private:
    std::shared_ptr<NotifyBusiness> _notifyBusiness;  // 外部构建的业务实例，覆盖全部 RPC 调用期。
};

}  // namespace notifyService
