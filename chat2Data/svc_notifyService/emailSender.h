#pragma once

#include <cstddef>
#include <sstream>
#include <string>

namespace notifyService {

struct mail_settings {
    std::string _username;  // SMTP 认证用户名。
    std::string _password;  // SMTP 授权码，仅用于认证，不写入日志。
    std::string _url;  // smtp:// 或 smtps:// 服务器地址，生产使用 TLS。
    std::string _from;  // 单个发件人邮箱，不包含显示名称。
};

class EmailSender {
public:
    /** @brief 保存管理者提供的 SMTP 配置，不逐字段校验、不连接服务器；配置复制异常向创建方传播。 */
    explicit EmailSender(const mail_settings& settings);
    /** @brief 释放配置；调用方须先回收仍在使用发送器的任务。 */
    virtual ~EmailSender();

    /**
     * @brief 同步发送单封邮件；调用方负责保证收件人、主题、正文符合业务约定。
     * @return SMTP 接收成功返回 true，CURL 配置或传输失败返回 false；不自动重试。
     * @throws std::exception 正文构造失败；调用前须由 NotifyBusiness 初始化 CURL 全局环境。
     * @note 每次调用独占 CURL 句柄，支持并发；连接超时 15 秒，总超时 30 秒。
     */
    virtual bool sendEmail(const std::string& to, const std::string& subject, const std::string& content);

    /** @brief 子类构造完整 RFC 邮件；content 在验证码子类中为六位数字，在普通子类中为 HTML。 */
    virtual std::stringstream buildEmailBody(const std::string& to, const std::string& subject,
                                            const std::string& content) = 0;

protected:
    /** @brief 逐行组织邮件头并追加正文；主题使用 UTF-8 encoded-word，HTML 使用 Base64 并折行。 */
    std::stringstream buildMessage(const std::string& to, const std::string& subject,
                                  const std::string& html) const;

    mail_settings _settings;  // 不可变 SMTP 认证、地址及发件人配置，由各次发送共享读取。

private:
    /** @brief CURL 借用输出缓冲及 stringstream；不接管其所有权，错误返回 CURL_READFUNC_ABORT。 */
    static std::size_t callback(char* buffer, std::size_t size, std::size_t count, void* userdata) noexcept;
};

}  // namespace notifyService
