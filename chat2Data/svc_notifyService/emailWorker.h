#pragma once

#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>

namespace notifyService {

class EmailSender;

struct EmailTask {
    std::string _toEmail;  // 单个收件人邮箱。
    std::string _subject;  // 邮件主题。
    std::string _content;  // 验证码正文或普通 HTML。
    std::shared_ptr<EmailSender> _emailSender;  // 任务共享发送器，保证排队及发送期间存活。
};

/** @brief 启停与析构由主线程顺序执行，其他线程可并发提交邮件任务。 */
class EmailWorker {
public:
    /** @brief 设置等待队列容量，不包含当前正在发送的任务；0 抛出 NOTIFY_INVALID_ARGUMENT。 */
    explicit EmailWorker(std::size_t capacity = 1024);
    /** @brief 停止接收任务并排空队列，回收线程；不向外抛出异常。 */
    ~EmailWorker() noexcept;

    EmailWorker(const EmailWorker&) = delete;
    EmailWorker& operator=(const EmailWorker&) = delete;

    /** @brief 启动线程，重复调用安全；创建线程失败向上传播 std::system_error，可重试。 */
    void start();
    /**
     * @brief 拒绝新任务并发送完所有已接收任务，等待线程退出；顺序重复调用安全，可再次 start。
     * @note 由主线程调用，与 start、析构顺序执行；禁止在发送器中调用，避免等待工作线程自身。
     */
    void stop();
    /**
     * @brief 在队列锁内检查运行状态并入队；邮件字段由上游业务保证，不在队列层检查。
     * @throws chat2Data::Chat2DataException 发送器为空、线程未启动/正在停止或等待队列已满。
     */
    void addTask(EmailTask task);

private:
    /** @brief 等待任务、在锁外执行发送；隔离单封邮件的失败和异常，继续处理后续任务。 */
    void workerThread();

    const std::size_t _capacity;  // 等待队列容量，避免 SMTP 堵塞时无限占用内存。
    bool _running;  // 在队列锁内保护的接收状态，false 时排空已有任务后退出。
    std::queue<EmailTask> _taskQueue;  // FIFO 等待队列，元素持有发送器共享引用。
    std::mutex _mutex;  // 保护接收状态和任务队列，不覆盖耗时的网络操作。
    std::condition_variable _cond;  // 有任务或停止时唤醒工作线程。
    std::thread _workerThread;  // 单个邮件发送线程，由 stop 完整回收。
};

}  // namespace notifyService
