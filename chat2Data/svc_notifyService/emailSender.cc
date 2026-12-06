#include <algorithm>
#include <limits>
#include <memory>

#include <bite_scaffold/log.h>
#include <butil/base64.h>
#include <curl/curl.h>

#include "emailSender.h"

namespace notifyService {
namespace {

static constexpr long CONNECT_TIMEOUT_SECONDS = 15;
static constexpr long SEND_TIMEOUT_SECONDS = 30;
static constexpr std::size_t SUBJECT_CHUNK_BYTES = 42;  // Base64 后保证单个 encoded-word 不超过 75 字符。
static constexpr std::size_t BODY_LINE_BYTES = 76;  // MIME Base64 行宽，不计 CRLF。

}  // namespace

EmailSender::EmailSender(const mail_settings& settings) : _settings(settings) {
}

EmailSender::~EmailSender() = default;

bool EmailSender::sendEmail(const std::string& to, const std::string& subject, const std::string& content) {
    //1.每次发送独占句柄和收件人链表，用智能指针覆盖提前返回及正文构造异常
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), &curl_easy_cleanup);
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> recipients(
        curl_slist_append(nullptr, to.c_str()), &curl_slist_free_all);
    if (!curl || !recipients) {
        ERR("{}", "创建邮件发送资源失败");
        return false;
    }
    std::stringstream body = buildEmailBody(to, subject, content);

    //2.配置 SMTP、认证和上传回调；CURL 只借用本作用域中的数据，perform 返回前均保持存活
    // NOSIGNAL 避免工作线程修改进程信号；保留默认的证书和主机名验证。
    if (curl_easy_setopt(curl.get(), CURLOPT_URL, _settings._url.c_str()) != CURLE_OK
        || curl_easy_setopt(curl.get(), CURLOPT_USERNAME, _settings._username.c_str()) != CURLE_OK
        || curl_easy_setopt(curl.get(), CURLOPT_PASSWORD, _settings._password.c_str()) != CURLE_OK
        || curl_easy_setopt(curl.get(), CURLOPT_MAIL_FROM, _settings._from.c_str()) != CURLE_OK
        || curl_easy_setopt(curl.get(), CURLOPT_MAIL_RCPT, recipients.get()) != CURLE_OK
        || curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT, CONNECT_TIMEOUT_SECONDS) != CURLE_OK
        || curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, SEND_TIMEOUT_SECONDS) != CURLE_OK
        || curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L) != CURLE_OK
        || curl_easy_setopt(curl.get(), CURLOPT_READFUNCTION, &EmailSender::callback) != CURLE_OK
        || curl_easy_setopt(curl.get(), CURLOPT_READDATA, &body) != CURLE_OK
        || curl_easy_setopt(curl.get(), CURLOPT_UPLOAD, 1L) != CURLE_OK) {
        ERR("{}", "设置邮件发送参数失败");
        return false;
    }

    //3.同步发送；队列工作线程承担耗时，不输出正文、主题或认证信息
    const CURLcode result = curl_easy_perform(curl.get());
    if (result != CURLE_OK) {
        ERR("SMTP 发送失败: recipient={}, reason={}", to, curl_easy_strerror(result));
        return false;
    }
    INF("SMTP 已接收邮件: recipient={}", to);
    return true;
}

std::stringstream EmailSender::buildMessage(const std::string& to, const std::string& subject,
                                            const std::string& html) const {
    //1.准备编码后的主题，分段时保持 UTF-8 字符完整
    std::string encodedSubject;
    for (std::size_t offset = 0; offset < subject.size();) {
        std::size_t end = std::min(offset + SUBJECT_CHUNK_BYTES, subject.size());
        // UTF-8 续字节不能作为下一个 encoded-word 的起点。
        while (end < subject.size() && (static_cast<unsigned char>(subject[end]) & 0xC0) == 0x80) {
            --end;
        }
        if (end == offset) {
            end = std::min(offset + SUBJECT_CHUNK_BYTES, subject.size());
        }
        std::string encoded;
        butil::Base64Encode(subject.substr(offset, end - offset), &encoded);
        if (offset != 0) {
            encodedSubject += "\r\n ";
        }
        encodedSubject += "=?UTF-8?B?" + encoded + "?=";
        offset = end;
    }

    //2.参考 MailClient::codeBody 逐行组织邮件头，用空行分隔邮件头和正文
    std::stringstream body;
    body << "From: <" << _settings._from << ">\r\n";
    body << "To: <" << to << ">\r\n";
    body << "Subject: " << encodedSubject << "\r\n";
    body << "MIME-Version: 1.0\r\n";
    body << "Content-Type: text/html; charset=UTF-8\r\n";
    body << "Content-Transfer-Encoding: base64\r\n";
    body << "\r\n";

    //3.追加编码后的 HTML 正文，按 MIME 行宽折行并保留原始 HTML 字节
    std::string encoded;
    butil::Base64Encode(html, &encoded);
    for (std::size_t offset = 0; offset < encoded.size(); offset += BODY_LINE_BYTES) {
        body << encoded.substr(offset, BODY_LINE_BYTES) << "\r\n";
    }
    return body;
}

std::size_t EmailSender::callback(char* buffer, std::size_t size, std::size_t count, void* userdata) noexcept {
    //1.框架要求使用借用指针；检查乘法和 streamsize 上限，任何异常都不能越过 C 回调边界
    if (!userdata || (size != 0 && count > std::numeric_limits<std::size_t>::max() / size)) {
        return CURL_READFUNC_ABORT;
    }
    const std::size_t capacity = size * count;
    if (capacity > static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max())) {
        return CURL_READFUNC_ABORT;
    }
    try {
        auto& body = *static_cast<std::stringstream*>(userdata);
        body.read(buffer, static_cast<std::streamsize>(capacity));
        return static_cast<std::size_t>(body.gcount());
    } catch (...) {
        return CURL_READFUNC_ABORT;
    }
}

}  // namespace notifyService
