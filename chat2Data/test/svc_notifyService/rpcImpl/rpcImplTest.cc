#include <brpc/controller.h>

#include "notifyBusiness.h"
#include "notifyServiceImpl.h"
#include "testSupport.h"

namespace notifyService {
namespace test {
namespace {

namespace rpc = chat2Data::notifyService;

class CountingClosure : public google::protobuf::Closure {
public:
    void Run() override { ++_calls; }
    int _calls = 0;  // 完成回调执行次数，调用同步结束后由测试读取。
};

class NotifyRpcTest : public testing::Test {
protected:
    void SetUp() override { initLog(); }
};

TEST_F(NotifyRpcTest, PreservesRequestIdClearsErrorsAndCompletesExactlyOnce) {
    auto sender = std::make_shared<RecordingSender>();
    auto business = std::make_shared<NotifyBusiness>(sender, sender);
    business->start();
    NotifyServiceImpl service(business);
    rpc::SendVerifyCodeRequest request;
    request.set_request_id("verify-id");
    request.set_email("a@b");
    request.set_code("000123");
    rpc::SendVerifyCodeResponse response;
    response.set_error_msg("stale");
    response.set_error_code(1);
    CountingClosure closure;
    service.SendVerifyCode(nullptr, &request, &response, &closure);
    EXPECT_EQ(closure._calls, 1);
    EXPECT_EQ(response.request_id(), "verify-id");
    EXPECT_EQ(response.error_code(), 0);
    EXPECT_TRUE(response.error_msg().empty());

    rpc::SendEmailRequest mail;
    mail.set_request_id("normal-id");
    mail.set_to_email("c@d");
    mail.set_subject("subject");
    mail.set_content("<p>html</p>");
    rpc::SendEmailResponse result;
    result.set_error_msg("stale");
    service.SendEmail(nullptr, &mail, &result, nullptr);
    EXPECT_EQ(result.request_id(), "normal-id");
    EXPECT_EQ(result.error_code(), 0);
    EXPECT_TRUE(result.error_msg().empty());
    business->stop();
    ASSERT_EQ(sender->tasks().size(), 2U);
    EXPECT_EQ(sender->tasks()[1]._toEmail, "c@d");
    EXPECT_EQ(sender->tasks()[1]._content, "<p>html</p>");
}

TEST_F(NotifyRpcTest, ConvertsStoppedWorkerToBusinessResponses) {
    auto sender = std::make_shared<RecordingSender>();
    auto business = std::make_shared<NotifyBusiness>(sender, sender);
    NotifyServiceImpl service(business);
    rpc::SendVerifyCodeRequest request;
    request.set_request_id("same-id");
    rpc::SendVerifyCodeResponse response;
    CountingClosure closure;
    service.SendVerifyCode(nullptr, &request, &response, &closure);
    EXPECT_EQ(response.request_id(), "same-id");
    EXPECT_EQ(response.error_code(), static_cast<int>(chat2Data::ErrorCode::NOTIFY_WORKER_STOPPED));
    EXPECT_FALSE(response.error_msg().empty());
    EXPECT_EQ(closure._calls, 1);

    rpc::SendEmailRequest mail;
    rpc::SendEmailResponse result;
    mail.set_request_id("normal-id");
    service.SendEmail(nullptr, &mail, &result, nullptr);
    EXPECT_EQ(result.request_id(), "normal-id");
    EXPECT_EQ(result.error_code(), static_cast<int>(chat2Data::ErrorCode::NOTIFY_WORKER_STOPPED));
    // 上游业务字段在通知服务中原样入队；工作线程启动后不再返回缺字段错误。
    business->start();
    service.SendVerifyCode(nullptr, &request, &response, nullptr);
    service.SendEmail(nullptr, &mail, &result, nullptr);
    business->stop();
    EXPECT_EQ(response.error_code(), 0);
    EXPECT_EQ(result.error_code(), 0);
    EXPECT_TRUE(response.error_msg().empty());
    EXPECT_TRUE(result.error_msg().empty());
    EXPECT_EQ(sender->tasks().size(), 2U);
}

TEST_F(NotifyRpcTest, ReturnsBeforeSmtpCompletesAndReportsQueueFull) {
    auto sender = std::make_shared<RecordingSender>(true);
    auto business = std::make_shared<NotifyBusiness>(sender, sender, 1);
    business->start();
    NotifyServiceImpl service(business);
    rpc::SendEmailRequest request;
    request.set_to_email("a@b");
    request.set_subject("subject");
    request.set_content("html");
    rpc::SendEmailResponse response;
    service.SendEmail(nullptr, &request, &response, nullptr);
    EXPECT_EQ(response.error_code(), 0);
    EXPECT_TRUE(sender->waitFor(1));
    service.SendEmail(nullptr, &request, &response, nullptr);
    EXPECT_EQ(response.error_code(), 0);
    CountingClosure closure;
    service.SendEmail(nullptr, &request, &response, &closure);
    EXPECT_EQ(response.error_code(), static_cast<int>(chat2Data::ErrorCode::NOTIFY_QUEUE_FULL));
    EXPECT_EQ(closure._calls, 1);
    sender->release();
    business->stop();
    EXPECT_EQ(sender->tasks().size(), 2U);
}

TEST_F(NotifyRpcTest, RejectsMissingBusiness) {
    expectError([] { NotifyServiceImpl service(nullptr); }, chat2Data::ErrorCode::NOTIFY_INVALID_ARGUMENT);
}

}  // namespace
}  // namespace test
}  // namespace notifyService
