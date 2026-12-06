#include "verifyCodeEmailSender.h"

namespace notifyService {

VerifyCodeEmailSender::VerifyCodeEmailSender(const mail_settings& settings) : EmailSender(settings) {
}

std::stringstream VerifyCodeEmailSender::buildEmailBody(const std::string& to, const std::string& subject,
                                                       const std::string& content) {
    //1.使用上游已生成的验证码构造邮件模板，正文沿用上游提供的值
    const std::string html = "<html><body><p>你的验证码是：<b>" + content
        + "</b></p><p>验证码将在5分钟后失效，请勿向他人泄露。</p></body></html>";
    return buildMessage(to, subject, html);
}

}  // namespace notifyService
