#include "notifyBusiness.h"
#include "testSupport.h"

namespace notifyService {
namespace test {
namespace {

class NotifyBusinessTest : public testing::Test {
protected:
    void SetUp() override { initLog(); }
};

TEST_F(NotifyBusinessTest, RoutesTemplatesAndPreservesTaskFields) {
    auto verify = std::make_shared<RecordingSender>();
    auto normal = std::make_shared<RecordingSender>();
    NotifyBusiness business(verify, normal);
    business.start();
    business.sendVerifyCodeEmail("verify@example.com", "000123");
    business.sendNormalEmail("normal@example.com", "中文主题", "<b>正文</b>");
    business.stop();
    ASSERT_EQ(verify->tasks().size(), 1U);
    ASSERT_EQ(normal->tasks().size(), 1U);
    EXPECT_EQ(verify->tasks()[0]._toEmail, "verify@example.com");
    EXPECT_EQ(verify->tasks()[0]._content, "000123");
    EXPECT_EQ(verify->tasks()[0]._subject, "邮箱验证码");
    EXPECT_EQ(normal->tasks()[0]._subject, "中文主题");
    EXPECT_EQ(normal->tasks()[0]._content, "<b>正文</b>");
}

TEST_F(NotifyBusinessTest, ForwardsCallerProvidedFieldsWithoutRevalidating) {
    auto verify = std::make_shared<RecordingSender>();
    auto normal = std::make_shared<RecordingSender>();
    NotifyBusiness business(verify, normal);
    const std::string recipient = "upstream-recipient";
    const std::string code = "code-from-cache";
    const std::string subject(256, 's');
    const std::string content(1024 * 1024 + 1, 'h');
    business.start();
    business.sendVerifyCodeEmail(recipient, code);
    business.sendNormalEmail(recipient, subject, content);
    business.sendVerifyCodeEmail("", "");
    business.sendNormalEmail("", "", "");
    business.stop();

    const auto verifyTasks = verify->tasks();
    const auto normalTasks = normal->tasks();
    ASSERT_EQ(verifyTasks.size(), 2U);
    ASSERT_EQ(normalTasks.size(), 2U);
    EXPECT_EQ(verifyTasks[0]._toEmail, recipient);
    EXPECT_EQ(verifyTasks[0]._content, code);
    EXPECT_EQ(normalTasks[0]._toEmail, recipient);
    EXPECT_EQ(normalTasks[0]._subject, subject);
    EXPECT_EQ(normalTasks[0]._content, content);
    EXPECT_TRUE(verifyTasks[1]._toEmail.empty());
    EXPECT_TRUE(verifyTasks[1]._content.empty());
    EXPECT_TRUE(normalTasks[1]._toEmail.empty());
    EXPECT_TRUE(normalTasks[1]._subject.empty());
    EXPECT_TRUE(normalTasks[1]._content.empty());
}

TEST_F(NotifyBusinessTest, RejectsMissingDependenciesAndPropagatesWorkerState) {
    auto sender = std::make_shared<RecordingSender>();
    expectError([&] { NotifyBusiness business(nullptr, sender); },
                chat2Data::ErrorCode::NOTIFY_INVALID_ARGUMENT);
    NotifyBusiness business(sender, sender);
    expectError([&] { business.sendVerifyCodeEmail("a@b", "123456"); },
                chat2Data::ErrorCode::NOTIFY_WORKER_STOPPED);
    business.start();
    business.stop();
    expectError([&] { business.sendNormalEmail("a@b", "subject", "html"); },
                chat2Data::ErrorCode::NOTIFY_WORKER_STOPPED);
}

TEST_F(NotifyBusinessTest, MultipleInstancesHaveIndependentQueuesAndSharedRuntime) {
    auto sender = std::make_shared<RecordingSender>();
    NotifyBusiness first(sender, sender);
    first.start();
    {
        NotifyBusiness second(sender, sender);
        second.start();
        second.sendVerifyCodeEmail("a@b", "123456");
    }
    first.sendVerifyCodeEmail("a@b", "000123");
    first.stop();
    EXPECT_EQ(sender->tasks().size(), 2U);
}

}  // namespace
}  // namespace test
}  // namespace notifyService
