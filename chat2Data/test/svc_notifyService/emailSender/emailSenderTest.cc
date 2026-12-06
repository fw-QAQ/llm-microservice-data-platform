#include <butil/base64.h>

#include "normalEmailSender.h"
#include "notifyBusiness.h"
#include "testSupport.h"
#include "verifyCodeEmailSender.h"

namespace notifyService {
namespace test {
namespace {

class EmailSenderTest : public testing::Test {
protected:
    void SetUp() override { initLog(); }
};

std::string decodeHtml(const std::string& message) {
    const std::size_t separator = message.find("\r\n\r\n");
    EXPECT_NE(separator, std::string::npos);
    if (separator == std::string::npos) {
        return "";
    }
    std::string encoded;
    for (std::size_t index = separator + 4; index < message.size(); ++index) {
        if (message[index] != '\r' && message[index] != '\n') {
            encoded += message[index];
        }
    }
    std::string decoded;
    EXPECT_TRUE(butil::Base64Decode(encoded, &decoded));
    return decoded;
}

TEST_F(EmailSenderTest, BuildsChineseSubjectAndPreservesHtmlBytes) {
    NormalEmailSender sender(mailSettings());
    const std::string html = "<html><body>中文\r\n.\r\n<b>正文</b></body></html>";
    const std::string message = sender.buildEmailBody("to@example.com", "中文主题", html).str();
    EXPECT_NE(message.find("From: <sender@example.com>\r\nTo: <to@example.com>\r\n"), std::string::npos);
    std::string subject;
    butil::Base64Encode("中文主题", &subject);
    EXPECT_NE(message.find("Subject: =?UTF-8?B?" + subject + "?="), std::string::npos);
    EXPECT_NE(message.find("Content-Type: text/html; charset=UTF-8"), std::string::npos);
    EXPECT_EQ(decodeHtml(message), html);
}

TEST_F(EmailSenderTest, EncodesLongUtf8SubjectWithoutSplittingCharacters) {
    NormalEmailSender sender(mailSettings());
    std::string subject;
    for (int index = 0; index < 80; ++index) {
        subject += "中";
    }
    const std::string message = sender.buildEmailBody("a@b", subject, "<b>html</b>").str();
    std::size_t offset = 0;
    std::string decodedSubject;
    while ((offset = message.find("=?UTF-8?B?", offset)) != std::string::npos) {
        const std::size_t end = message.find("?=", offset + 10);
        ASSERT_NE(end, std::string::npos);
        EXPECT_LE(end + 2 - offset, 75U);
        std::string decoded;
        ASSERT_TRUE(butil::Base64Decode(message.substr(offset + 10, end - offset - 10), &decoded));
        EXPECT_EQ(decoded.size() % 3, 0U);
        decodedSubject += decoded;
        offset = end + 2;
    }
    EXPECT_EQ(decodedSubject, subject);
}

TEST_F(EmailSenderTest, VerifyTemplateContainsCodeAndFiveMinuteExpiry) {
    VerifyCodeEmailSender sender(mailSettings());
    const std::string html = decodeHtml(sender.buildEmailBody("a@b", "邮箱验证码", "000123").str());
    EXPECT_NE(html.find("<b>000123</b>"), std::string::npos);
    EXPECT_NE(html.find("5分钟"), std::string::npos);
}

TEST_F(EmailSenderTest, KeepsAdministratorConfigurationWithoutFieldValidation) {
    for (int field = 0; field < 4; ++field) {
        auto settings = mailSettings();
        if (field == 0) { settings._username.clear(); }
        if (field == 1) { settings._password.clear(); }
        if (field == 2) { settings._url = "file:///tmp/mail"; }
        if (field == 3) { settings._from = "a@b\r\nBcc:x@y"; }
        NormalEmailSender sender(settings);
        const std::string message = sender.buildEmailBody("a@b", "subject", "html").str();
        EXPECT_NE(message.find("From: <" + settings._from + ">\r\n"), std::string::npos);
    }
    EXPECT_NO_THROW(NormalEmailSender sender(mail_settings{}));
    EXPECT_NO_THROW(VerifyCodeEmailSender sender(mail_settings{}));
}

TEST_F(EmailSenderTest, SendsBothTemplatesThroughRealCurlAndLocalSmtp) {
    // 业务先初始化 CURL，全局初始化结束后才启动 SMTP 测试线程。
    NotifyBusiness runtime(mailSettings());
    SmtpServer smtp;
    NormalEmailSender normal(mailSettings(smtp.url()));
    VerifyCodeEmailSender verify(mailSettings(smtp.url()));
    const std::string html = "<p>普通 HTML</p>\n.\n" + std::string(20000, 'x');
    ASSERT_TRUE(normal.sendEmail("normal@example.com", "报告", html));
    ASSERT_TRUE(verify.sendEmail("verify@example.com", "验证码", "000123"));
    ASSERT_TRUE(smtp.waitFor(2));
    const auto messages = smtp.messages();
    EXPECT_EQ(decodeHtml(messages[0]), html);
    EXPECT_NE(decodeHtml(messages[1]).find("000123"), std::string::npos);
}

TEST_F(EmailSenderTest, ReturnsFalseForSmtpRejectionAndConnectionFailure) {
    NotifyBusiness runtime(mailSettings());
    SmtpServer smtp(true);
    NormalEmailSender rejected(mailSettings(smtp.url()));
    EXPECT_FALSE(rejected.sendEmail("a@b", "subject", "html"));
    NormalEmailSender unavailable(mailSettings());
    EXPECT_FALSE(unavailable.sendEmail("a@b", "subject", "html"));
    EXPECT_TRUE(smtp.messages().empty());
}

}  // namespace
}  // namespace test
}  // namespace notifyService
