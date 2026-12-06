#include <atomic>
#include <set>

#include "testSupport.h"

namespace notifyService {
namespace test {
namespace {

class EmailWorkerTest : public testing::Test {
protected:
    void SetUp() override { initLog(); }
};

EmailTask makeTask(const std::shared_ptr<EmailSender>& sender, const std::string& content = "content") {
    EmailTask task;
    task._toEmail = "receiver@example.com";
    task._subject = "subject";
    task._content = content;
    task._emailSender = sender;
    return task;
}

TEST_F(EmailWorkerTest, RejectsInvalidCapacitySenderAndStoppedQueue) {
    expectError([] { EmailWorker worker(0); }, chat2Data::ErrorCode::NOTIFY_INVALID_ARGUMENT);
    EmailWorker worker;
    auto sender = std::make_shared<RecordingSender>();
    expectError([&] { worker.addTask(makeTask(sender)); }, chat2Data::ErrorCode::NOTIFY_WORKER_STOPPED);
    worker.start();
    expectError([&] { worker.addTask(makeTask(nullptr)); }, chat2Data::ErrorCode::NOTIFY_INVALID_ARGUMENT);
    worker.stop();
    expectError([&] { worker.addTask(makeTask(sender)); }, chat2Data::ErrorCode::NOTIFY_WORKER_STOPPED);
}

TEST_F(EmailWorkerTest, DrainsInFifoOrderAcrossFailureAndException) {
    auto sender = std::make_shared<RecordingSender>();
    EmailWorker worker;
    worker.start();
    worker.start();
    for (const std::string content : {"first", "fail", "throw", "last"}) {
        worker.addTask(makeTask(sender, content));
    }
    worker.stop();
    const auto tasks = sender->tasks();
    ASSERT_EQ(tasks.size(), 4U);
    EXPECT_EQ(tasks[0]._content, "first");
    EXPECT_EQ(tasks[3]._content, "last");
    worker.stop();
    worker.start();
    worker.addTask(makeTask(sender, "restart"));
    worker.stop();
    EXPECT_EQ(sender->tasks().size(), 5U);
}

TEST_F(EmailWorkerTest, EnforcesCapacityAndRetainsAcceptedTasks) {
    auto sender = std::make_shared<RecordingSender>(true);
    EmailWorker worker(1);
    worker.start();
    worker.addTask(makeTask(sender, "in-flight"));
    const bool entered = sender->waitFor(1);
    EXPECT_TRUE(entered);
    worker.addTask(makeTask(sender, "queued"));
    expectError([&] { worker.addTask(makeTask(sender)); }, chat2Data::ErrorCode::NOTIFY_QUEUE_FULL);
    sender->release();
    worker.stop();
    ASSERT_EQ(sender->tasks().size(), 2U);
    EXPECT_EQ(sender->tasks()[1]._content, "queued");
}

TEST_F(EmailWorkerTest, ConcurrentProducersAndMainThreadStopAccountForEveryAcceptedTask) {
    auto sender = std::make_shared<RecordingSender>();
    EmailWorker worker(1024);
    worker.start();
    worker.addTask(makeTask(sender, "seed"));
    std::atomic<int> accepted{1};
    std::vector<std::thread> producers;
    for (int index = 0; index < 4; ++index) {
        producers.emplace_back([&, index] {
            for (int number = 0; number < 100; ++number) {
                try {
                    worker.addTask(makeTask(sender, std::to_string(index * 100 + number)));
                    ++accepted;
                } catch (const chat2Data::Chat2DataException& error) {
                    EXPECT_EQ(error.getErrorCode(), chat2Data::ErrorCode::NOTIFY_WORKER_STOPPED);
                }
            }
        });
    }
    // 主线程停止工作线程，同时允许生产线程继续入队并接收停止状态。
    worker.stop();
    for (auto& producer : producers) {
        producer.join();
    }
    const auto tasks = sender->tasks();
    EXPECT_EQ(tasks.size(), static_cast<std::size_t>(accepted.load()));
    std::set<std::string> contents;
    for (const auto& task : tasks) {
        contents.insert(task._content);
    }
    EXPECT_EQ(contents.size(), tasks.size());
}

TEST_F(EmailWorkerTest, DestructorDrainsAndReleasesSenderOwnership) {
    std::weak_ptr<RecordingSender> reference;
    {
        auto sender = std::make_shared<RecordingSender>(true);
        reference = sender;
        EmailWorker worker;
        worker.start();
        worker.addTask(makeTask(sender));
        EXPECT_TRUE(sender->waitFor(1));
        sender.reset();
        EXPECT_FALSE(reference.expired());
        if (auto retained = reference.lock()) {
            retained->release();
        }
    }
    EXPECT_TRUE(reference.expired());
}

}  // namespace
}  // namespace test
}  // namespace notifyService
