#pragma once

#include "emailSender.h"

namespace notifyService {

class VerifyCodeEmailSender : public EmailSender {
public:
    /** @brief 保存 SMTP 配置，不逐字段校验；配置复制异常交给创建方处理。 */
    explicit VerifyCodeEmailSender(const mail_settings& settings);
    /** @brief 将上游提供的验证码 content 放入含五分钟失效提示的 HTML，不重复校验验证码。 */
    std::stringstream buildEmailBody(const std::string& to, const std::string& subject,
                                    const std::string& content) override;
};

}  // namespace notifyService
