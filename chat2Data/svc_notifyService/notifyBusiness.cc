#include <utility>

#include <bite_scaffold/log.h>
#include <curl/curl.h>

#include "emailSender.h"
#include "errorHandler.h"
#include "normalEmailSender.h"
#include "notifyBusiness.h"
#include "verifyCodeEmailSender.h"

namespace notifyService {

struct NotifyBusiness::CurlRuntime {
    CurlRuntime() {
        // 容器的 libcurl 7.81 不支持并发全局初始化；首次业务构造必须早于工作线程与 RPC 监听。
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::NOTIFY_CURL_INIT_ERROR);
        }
    }
    ~CurlRuntime() {
        curl_global_cleanup();
    }
};

// 构造函数 try 块覆盖委托参数中 make_shared 的分配及构造异常，避免在创建前逐字段检查配置。
NotifyBusiness::NotifyBusiness(const mail_settings& settings, std::size_t capacity) try
    : NotifyBusiness(std::make_shared<VerifyCodeEmailSender>(settings),
                     std::make_shared<NormalEmailSender>(settings), capacity) {
} catch (const chat2Data::Chat2DataException&) {
    // 已分类的队列或 CURL 初始化故障保留原有错误码。
    throw;
} catch (...) {
    throw chat2Data::Chat2DataException(chat2Data::ErrorCode::NOTIFY_INVALID_ARGUMENT);
}

NotifyBusiness::NotifyBusiness(std::shared_ptr<EmailSender> verifySender, std::shared_ptr<EmailSender> normalSender,
                               std::size_t capacity)
    : _verifyCodeEmailSender(std::move(verifySender)), _normalEmailSender(std::move(normalSender)),
      _emailWorker(capacity) {
    //1.依赖在构造时检查，工作线程只接收具有有效发送器的任务
    if (!_verifyCodeEmailSender || !_normalEmailSender) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::NOTIFY_INVALID_ARGUMENT);
    }

    //2.多个业务对象共用进程级环境，避免其中一个对象销毁时清理其他对象正在使用的 CURL
    // 函数静态对象由 C++11 保证只初始化一次，进程结束时才做全局清理。
    static const std::shared_ptr<CurlRuntime> CURL_RUNTIME = std::make_shared<CurlRuntime>();
    _curlRuntime = CURL_RUNTIME;
}

NotifyBusiness::~NotifyBusiness() {
    stop();
}

void NotifyBusiness::start() {
    _emailWorker.start();
}

void NotifyBusiness::stop() {
    _emailWorker.stop();
}

void NotifyBusiness::sendVerifyCodeEmail(const std::string& to, const std::string& code) {
    //1.使用上游提供的收件人与验证码组织任务，不重复检查业务字段
    EmailTask task;
    task._toEmail = to;
    task._subject = "邮箱验证码";
    task._content = code;
    task._emailSender = _verifyCodeEmailSender;

    //2.在队列锁内完成接收判定，邮件在后台发送，不等待 SMTP
    _emailWorker.addTask(std::move(task));
    INF("验证码邮件任务已入队: recipient={}", to);
}

void NotifyBusiness::sendNormalEmail(const std::string& to, const std::string& subject, const std::string& content) {
    //1.使用调用方已经组织好的邮件字段创建任务，不重复检查收件人、主题或正文
    EmailTask task;
    task._toEmail = to;
    task._subject = subject;
    task._content = content;
    task._emailSender = _normalEmailSender;

    //2.任务共享普通邮件发送器，工作线程在锁外执行发送
    _emailWorker.addTask(std::move(task));
    INF("普通邮件任务已入队: recipient={}", to);
}

}  // namespace notifyService
