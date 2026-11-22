
#include "mail.h"

#include <cstdlib>
#include <curl/curl.h>
#include <iostream>

namespace bitecode {

// 1. 构造函数
MailClient::MailClient(const mail_settings& settings)
    : _settings(settings)
{

    // 初始化 libcurl。

    CURLcode ret = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (ret != CURLE_OK) {
    throw std::runtime_error(curl_easy_strerror(ret));
}
}

// 2. 析构函数
MailClient::~MailClient()
{

    // 释放全局资源。
    curl_global_cleanup();
}

// 3. 发送验证码
bool MailClient::send(
    const std::string& to,
    const std::string& code
)
{

    // 创建 CURL* 句柄，检查是否成功。
    CURL* curl = curl_easy_init();
    if (!curl) {
        std::cerr << "curl_easy_init failed" << std::endl;
        return false;
    }

    // 设置连接超时 15 秒，总超时 30 秒。

    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);

    curl_easy_setopt(curl, CURLOPT_URL, _settings.url.c_str());
    curl_easy_setopt(curl, CURLOPT_USERNAME, _settings.username.c_str());
    curl_easy_setopt(curl, CURLOPT_PASSWORD, _settings.password.c_str());
    curl_easy_setopt(curl, CURLOPT_MAIL_FROM, _settings.from.c_str());

    // 创建 curl_slist 收件人列表。
    // 设置 CURLOPT_MAIL_RCPT。
    curl_slist* recipients =
        curl_slist_append(nullptr, to.c_str());

    if (!recipients) {
        curl_easy_cleanup(curl);
        return false;
    }
    curl_easy_setopt(curl, CURLOPT_MAIL_RCPT, recipients);


    std::stringstream body = codeBody(to, code);
    curl_easy_setopt(curl, CURLOPT_READDATA, &body);
    curl_easy_setopt(curl, CURLOPT_READFUNCTION, callback);
    curl_easy_setopt(curl, CURLOPT_UPLOAD, 1L);

    // 执行 curl_easy_perform()。
    // 检查返回值。
    CURLcode ret = curl_easy_perform(curl);
    if (ret != CURLE_OK) {
    std::cerr << "SMTP failed: "
              << curl_easy_strerror(ret) << '\n';

    curl_slist_free_all(recipients);
    curl_easy_cleanup(curl);

    return false;
}

std::cout << "SMTP transfer succeeded\n";

curl_slist_free_all(recipients);
curl_easy_cleanup(curl);

return true;
}

// 4. 构造邮件正文
std::stringstream MailClient::codeBody(
    const std::string& to,
    const std::string& code
)
{
    std::stringstream body;
    body << "From: " << _settings.from << "\r\n";
    body << "To: " << to << "\r\n";
    body << "Subject: Verification code\r\n";
    body << "MIME-Version: 1.0\r\n";
    body << "Content-Type: text/html; charset=UTF-8\r\n";
    body << "\r\n";
    body << "<html><body>";
    body << "<p>Your verification code: <b>" << code <<"  " << " 5 minutes" << "</b></p>";
    body << "</body></html>\r\n";


    return body;
}

// 5. 邮件内容上传回调
size_t MailClient::callback(
    char* buffer,
    size_t size,
    size_t nitems,
    void* userdata
)
{

    std::stringstream* ss = static_cast<std::stringstream*>(userdata);
    ss->read(buffer, size * nitems);
    return static_cast<size_t>(ss->gcount());
}

} // namespace bitecode
