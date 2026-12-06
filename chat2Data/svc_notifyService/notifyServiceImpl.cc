#include <utility>

#include <bite_scaffold/log.h>
#include <brpc/closure_guard.h>

#include "errorHandler.h"
#include "notifyBusiness.h"
#include "notifyServiceImpl.h"

namespace notifyService {

NotifyServiceImpl::NotifyServiceImpl(std::shared_ptr<NotifyBusiness> business)
    : _notifyBusiness(std::move(business)) {
    if (!_notifyBusiness) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::NOTIFY_INVALID_ARGUMENT);
    }
}

NotifyServiceImpl::~NotifyServiceImpl() = default;

void NotifyServiceImpl::SendVerifyCode(google::protobuf::RpcController*,
                                      const chat2Data::notifyService::SendVerifyCodeRequest* request,
                                      chat2Data::notifyService::SendVerifyCodeResponse* response,
                                      google::protobuf::Closure* done) {
    //1.管理完成回调并清除旧响应，成功或失败都回显本次请求 ID
    brpc::ClosureGuard doneGuard(done);
    response->Clear();
    response->set_request_id(request->request_id());

    //2.邮件字段直接交给业务入口入队；成功只表示任务已被工作队列接收
    chat2Data::ErrorCode errorCode = chat2Data::ErrorCode::SUCCESS;
    try {
        _notifyBusiness->sendVerifyCodeEmail(request->email(), request->code());
    } catch (const chat2Data::Chat2DataException& error) {
        errorCode = error.getErrorCode();
    } catch (...) {
        errorCode = chat2Data::ErrorCode::NOTIFY_BUSINESS_ERROR;
    }

    //3.将异常转换为协议错误，不让异常越过 RPC 边界，不记录验证码正文
    response->set_error_code(static_cast<int>(errorCode));
    if (errorCode != chat2Data::ErrorCode::SUCCESS) {
        response->set_error_msg(chat2Data::error2String(errorCode));
        WRN("验证码邮件 RPC 失败: errorCode={}", static_cast<int>(errorCode));
    }
}

void NotifyServiceImpl::SendEmail(google::protobuf::RpcController*,
                                 const chat2Data::notifyService::SendEmailRequest* request,
                                 chat2Data::notifyService::SendEmailResponse* response,
                                 google::protobuf::Closure* done) {
    //1.所有返回路径都调用完成回调，复用响应时不保留上次错误
    brpc::ClosureGuard doneGuard(done);
    response->Clear();
    response->set_request_id(request->request_id());

    //2.将调用方提供的主题、正文和收件人原样交给业务层，不重复校验
    chat2Data::ErrorCode errorCode = chat2Data::ErrorCode::SUCCESS;
    try {
        _notifyBusiness->sendNormalEmail(request->to_email(), request->subject(), request->content());
    } catch (const chat2Data::Chat2DataException& error) {
        errorCode = error.getErrorCode();
    } catch (...) {
        errorCode = chat2Data::ErrorCode::NOTIFY_BUSINESS_ERROR;
    }

    //3.成功保持空错误描述，失败返回项目错误描述，避免泄露内部异常正文
    response->set_error_code(static_cast<int>(errorCode));
    if (errorCode != chat2Data::ErrorCode::SUCCESS) {
        response->set_error_msg(chat2Data::error2String(errorCode));
        WRN("普通邮件 RPC 失败: errorCode={}", static_cast<int>(errorCode));
    }
}

}  // namespace notifyService
