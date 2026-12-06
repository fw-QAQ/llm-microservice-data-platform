#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <bite_scaffold/log.h>
#include <boost/asio.hpp>
#include <gtest/gtest.h>

#include "emailSender.h"
#include "emailWorker.h"
#include "errorHandler.h"

namespace notifyService {
namespace test {

/** @brief 创建仅用于本机测试的 SMTP 配置，不包含真实认证信息。 */
inline mail_settings mailSettings(const std::string& url = "smtp://127.0.0.1:1") {
    mail_settings settings;
    settings._username = "sender@example.com";
    settings._password = "test-only";
    settings._from = settings._username;
    settings._url = url;
    return settings;
}

/** @brief 初始化所有测试共用的项目日志。 */
inline void initLog() {
    static const bool INITIALIZED = [] {
        bitelog::log_settings settings;
        settings.level = spdlog::level::warn;
        bitelog::bitelog_init(settings);
        return true;
    }();
    (void)INITIALIZED;
}

/** @brief 检查项目异常的具体业务码，防止任意异常被误认为预期失败。 */
inline void expectError(const std::function<void()>& operation, chat2Data::ErrorCode expected) {
    try {
        operation();
        FAIL() << "未抛出预期业务异常";
    } catch (const chat2Data::Chat2DataException& error) {
        EXPECT_EQ(error.getErrorCode(), expected);
        EXPECT_NE(std::string(error.what()).find("[notifyService]:"), std::string::npos);
    }
}

/** @brief 记录真实入队参数并提供可控发送阻塞、失败、异常，验证队列同步。 */
class RecordingSender : public EmailSender {
public:
    explicit RecordingSender(bool blocked = false) : EmailSender(mailSettings()), _blocked(blocked) {}

    std::stringstream buildEmailBody(const std::string&, const std::string&, const std::string&) override {
        return std::stringstream();
    }

    bool sendEmail(const std::string& to, const std::string& subject, const std::string& content) override {
        std::unique_lock<std::mutex> lock(_mutex);
        EmailTask task;
        task._toEmail = to;
        task._subject = subject;
        task._content = content;
        _tasks.push_back(std::move(task));
        _changed.notify_all();
        _changed.wait(lock, [this] { return !_blocked; });
        if (content == "throw") {
            throw std::runtime_error("test-only");
        }
        return content != "fail";
    }

    bool waitFor(std::size_t count) {
        std::unique_lock<std::mutex> lock(_mutex);
        return _changed.wait_for(lock, std::chrono::seconds(5), [this, count] { return _tasks.size() >= count; });
    }

    void release() {
        std::lock_guard<std::mutex> lock(_mutex);
        _blocked = false;
        _changed.notify_all();
    }

    std::vector<EmailTask> tasks() {
        std::lock_guard<std::mutex> lock(_mutex);
        return _tasks;
    }

private:
    bool _blocked;  // 发送是否等待测试放行，由互斥锁保护。
    std::mutex _mutex;  // 保护记录及放行状态。
    std::condition_variable _changed;  // 通知发送进入及放行事件。
    std::vector<EmailTask> _tasks;  // 仅记录字段，不反向持有发送器，避免共享指针环。
};

/** @brief 使用 Boost.Asio 提供本机 SMTP 应答，捕获 CURL 实际上传的 MIME，不向外发送邮件。 */
class SmtpServer {
public:
    explicit SmtpServer(bool reject = false)
        : _acceptor(_context, boost::asio::ip::tcp::endpoint(boost::asio::ip::address_v4::loopback(), 0)),
          _reject(reject), _port(_acceptor.local_endpoint().port()), _thread([this] { run(); }) {}

    ~SmtpServer() {
        _stopping.store(true);
        // 专用网络接口唤醒 accept；所有客户端都使用 3 秒读写期限，析构不会无限等待。
        boost::system::error_code error;
        boost::asio::ip::tcp::socket wake(_context);
        wake.connect(boost::asio::ip::tcp::endpoint(boost::asio::ip::address_v4::loopback(), _port), error);
        if (_thread.joinable()) {
            _thread.join();
        }
    }

    std::string url() const { return "smtp://127.0.0.1:" + std::to_string(_port); }

    bool waitFor(std::size_t count) {
        std::unique_lock<std::mutex> lock(_mutex);
        return _changed.wait_for(lock, std::chrono::seconds(5), [this, count] { return _messages.size() >= count; });
    }

    std::vector<std::string> messages() {
        std::lock_guard<std::mutex> lock(_mutex);
        return _messages;
    }

private:
    void run() {
        while (!_stopping.load()) {
            boost::asio::ip::tcp::iostream stream;
            boost::system::error_code error;
            _acceptor.accept(stream.socket(), error);
            if (error || _stopping.load()) {
                return;
            }
            stream.expires_after(std::chrono::seconds(3));
            stream << "220 localhost ESMTP\r\n" << std::flush;
            std::string line;
            std::string message;
            bool readingBody = false;
            bool authenticating = false;
            while (std::getline(stream, line)) {
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                if (readingBody) {
                    if (line != ".") {
                        message += line + "\r\n";
                        continue;
                    }
                    {
                        std::lock_guard<std::mutex> lock(_mutex);
                        _messages.push_back(message);
                        _changed.notify_all();
                    }
                    readingBody = false;
                    stream << "250 queued\r\n";
                } else if (authenticating) {
                    authenticating = false;
                    stream << "235 authenticated\r\n";
                } else if (line.compare(0, 4, "EHLO") == 0) {
                    stream << "250-localhost\r\n250 AUTH PLAIN\r\n";
                } else if (line == "AUTH PLAIN") {
                    authenticating = true;
                    stream << "334 \r\n";
                } else if (line.compare(0, 4, "AUTH") == 0) {
                    stream << "235 authenticated\r\n";
                } else if (line.compare(0, 4, "RCPT") == 0 && _reject) {
                    stream << "550 rejected\r\n";
                } else if (line == "DATA") {
                    readingBody = true;
                    stream << "354 send body\r\n";
                } else if (line == "QUIT") {
                    stream << "221 bye\r\n" << std::flush;
                    break;
                } else {
                    stream << "250 ok\r\n";
                }
                stream << std::flush;
            }
        }
    }

    boost::asio::io_context _context;  // 本机网络 I/O 上下文。
    boost::asio::ip::tcp::acceptor _acceptor;  // 系统分配端口的本机 SMTP 监听。
    bool _reject;  // 是否模拟收件人拒收。
    unsigned short _port;  // 在启动线程前保存监听端口。
    std::atomic<bool> _stopping{false};  // 析构请求退出 accept 循环。
    std::mutex _mutex;  // 保护已上传邮件。
    std::condition_variable _changed;  // 通知收到 SMTP DATA。
    std::vector<std::string> _messages;  // CURL 实际上传的完整 MIME。
    std::thread _thread;  // 析构时先唤醒监听再回收。
};

}  // namespace test
}  // namespace notifyService
