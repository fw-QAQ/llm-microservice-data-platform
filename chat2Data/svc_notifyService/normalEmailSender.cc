#include "normalEmailSender.h"

namespace notifyService {

NormalEmailSender::NormalEmailSender(const mail_settings& settings) : EmailSender(settings) {
}

std::stringstream NormalEmailSender::buildEmailBody(const std::string& to, const std::string& subject,
                                                   const std::string& content) {
    //1.普通 HTML 与验证码模板分别构造，共用 SMTP 的 MIME 编码
    return buildMessage(to, subject, content);
}

}  // namespace notifyService
