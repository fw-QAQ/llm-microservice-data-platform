#pragma once

#include <cstddef>
#include <memory>
#include <string>

#include "emailWorker.h"

namespace notifyService {

class EmailSender;
struct mail_settings;

class NotifyBusiness {
public:
    /**
     * @brief 初始化进程级 CURL 环境并创建两类发送器；在启动服务线程前构造，不自动启动队列。
     * @param settings 管理者提供的 SMTP 配置，原样交给发送器，不逐字段校验。
     * @param capacity 等待队列容量，约束由 EmailWorker 处理。
     * @throws chat2Data::Chat2DataException 创建发送器的异常转换为 NOTIFY_INVALID_ARGUMENT，
     *         已分类的 CURL 初始化、队列等项目异常保留原错误码。
     */
    explicit NotifyBusiness(const mail_settings& settings, std::size_t capacity = 1024);
    /** @brief 注入发送器供测试或扩展投递实现；两者须非空，仍负责 CURL 全局环境和队列生命周期。 */
    NotifyBusiness(std::shared_ptr<EmailSender> verifySender, std::shared_ptr<EmailSender> normalSender,
                   std::size_t capacity = 1024);
    /** @brief 排空邮件队列再释放发送器及 CURL 环境引用，不向外抛出异常。 */
    ~NotifyBusiness();

    /** @brief 由主线程启动工作线程，与 stop、析构顺序执行；重复调用安全。 */
    void start();
    /** @brief 停止接收任务并排空队列，等待工作线程结束；由主线程调用，与 start、析构顺序执行。 */
    void stop();
    /**
     * @brief 使用上游提供的收件人与验证码提交任务，不重复校验其内容。
     * @param to 调用方已确认的收件人邮箱。
     * @param code 上游生成或从缓存取得的验证码，原样交给邮件模板。
     * @throws chat2Data::Chat2DataException 线程未启动/停止中或队列已满。
     * @note 返回仅表示任务已入队；SMTP 投递在后台执行，失败记日志。
     */
    void sendVerifyCodeEmail(const std::string& to, const std::string& code);
    /**
     * @brief 使用调用方已组织好的邮件字段提交任务，不重复校验其格式、长度或内容。
     * @param to 调用方已确认的收件人邮箱。
     * @param subject 调用方提供的邮件主题。
     * @param content 调用方提供的 HTML 正文。
     * @throws chat2Data::Chat2DataException 线程未启动/停止中或队列已满。
     * @note 返回表示入队成功，不代表投递成功；正文按原始 HTML 编码。
     */
    void sendNormalEmail(const std::string& to, const std::string& subject, const std::string& content);

private:
    struct CurlRuntime;
    std::shared_ptr<CurlRuntime> _curlRuntime;  // 进程共享的全局环境，最终在进程退出时清理。
    std::shared_ptr<EmailSender> _verifyCodeEmailSender;  // 验证码模板发送器，由任务共享持有。
    std::shared_ptr<EmailSender> _normalEmailSender;  // 普通 HTML 发送器，由任务共享持有。
    EmailWorker _emailWorker;  // 最后构造、最先析构，释放发送器前排空邮件任务。
};

}  // namespace notifyService
