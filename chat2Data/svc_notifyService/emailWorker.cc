#include <exception>
#include <utility>

#include <bite_scaffold/log.h>

#include "emailSender.h"
#include "emailWorker.h"
#include "errorHandler.h"

namespace notifyService {

EmailWorker::EmailWorker(std::size_t capacity) : _capacity(capacity), _running(false) {
    if (capacity == 0) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::NOTIFY_INVALID_ARGUMENT);
    }
}

EmailWorker::~EmailWorker() noexcept {
    try {
        stop();
    } catch (...) {
        // 线程同步失败后不能安全释放队列及发送器。
        std::terminate();
    }
}

void EmailWorker::start() {
    //1.在队列锁内完成启动，线程创建成功后才允许其他线程入队
    std::lock_guard<std::mutex> lock(_mutex);
    if (_running) {
        return;
    }
    _workerThread = std::thread(&EmailWorker::workerThread, this);
    _running = true;
    INF("{}", "邮件工作线程已启动");
}

void EmailWorker::stop() {
    //1.在队列锁内禁止新任务，与 addTask、工作线程同步运行状态
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _running = false;
    }
    _cond.notify_one();

    //2.释放队列锁后等待工作线程，使其仍能取出剩余任务并退出；启停由主线程顺序调用
    if (_workerThread.joinable()) {
        _workerThread.join();
        INF("{}", "邮件任务已排空，工作线程已停止");
    }
}

void EmailWorker::addTask(EmailTask task) {
    //1.任务持有发送器，避免发送期间被业务对象释放；仅在此检查队列运行状态
    if (!task._emailSender) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::NOTIFY_INVALID_ARGUMENT);
    }
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (!_running) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::NOTIFY_WORKER_STOPPED);
        }
        if (_taskQueue.size() >= _capacity) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::NOTIFY_QUEUE_FULL);
        }
        _taskQueue.push(std::move(task));
    }
    _cond.notify_one();
}

void EmailWorker::workerThread() {
    while (true) {
        //1.等待任务或停止；停止时只在队列已空后退出，保证已接收任务不丢失
        EmailTask task;
        {
            std::unique_lock<std::mutex> lock(_mutex);
            _cond.wait(lock, [this] { return !_running || !_taskQueue.empty(); });
            if (_taskQueue.empty() && !_running) {
                return;
            }
            task = std::move(_taskQueue.front());
            _taskQueue.pop();
        }

        //2.锁外发送；单次发送失败不终止线程，不重试，避免 SMTP 已接收时重复投递
        try {
            if (!task._emailSender->sendEmail(task._toEmail, task._subject, task._content)) {
                ERR("异步邮件投递失败: recipient={}, errorCode={}", task._toEmail,
                    static_cast<int>(chat2Data::ErrorCode::NOTIFY_SEND_ERROR));
            }
        } catch (...) {
            ERR("邮件发送发生异常，继续后续任务: recipient={}", task._toEmail);
        }
    }
}

}  // namespace notifyService
