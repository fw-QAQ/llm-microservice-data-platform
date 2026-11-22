
#pragma once

#include <curl/curl.h>

#include <memory>
#include <sstream>
#include <string>

namespace bitecode {

// SMTP 邮件服务器配置
struct mail_settings {
    std::string username;
    std::string password;
    std::string url;
    std::string from;
};

// 验证码客户端抽象基类
class CodeClient {
public:
    CodeClient() = default;
    virtual ~CodeClient() = default;

    virtual bool send(
        const std::string& to,
        const std::string& code
    ) = 0;
};

// 邮件验证码客户端
class MailClient : public CodeClient {
public:
    using ptr = std::shared_ptr<MailClient>;

    // 初始化 libcurl，保存 SMTP 配置
    explicit MailClient(const mail_settings& settings);

    // 释放资源
    ~MailClient() override;

    // 发送验证码
    bool send(
        const std::string& to,
        const std::string& code
    ) override;

private:
    // 构造邮件正文
    std::stringstream codeBody(
        const std::string& to,
        const std::string& code
    );

    // libcurl 上传数据回调
    static size_t callback(
        char* buffer,
        size_t size,
        size_t nitems,
        void* userdata
    );

private:
    const std::string _title = "邮箱验证码";
    mail_settings _settings;
};

} // namespace bitecode
