#pragma once

#include "emailSender.h"

namespace notifyService {

class NormalEmailSender : public EmailSender {
public:
    /** @brief 保存 SMTP 配置，不逐字段校验；配置复制异常交给创建方处理。 */
    explicit NormalEmailSender(const mail_settings& settings);
    /** @brief 按调用方主题和 HTML 正文构造普通邮件，不改写 HTML。 */
    std::stringstream buildEmailBody(const std::string& to, const std::string& subject,
                                    const std::string& content) override;
};

}  // namespace notifyService
