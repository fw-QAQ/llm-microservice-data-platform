#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ai_chat_sdk { class ChatSDK; }
namespace biterpc { class SvcChannels; }
namespace chat2Data { namespace AiService { class SendMessageRequest; } }
namespace Json { class Value; }

namespace aiService {

// 处理一次提问。模型输入可以包含样本和提示词，历史记录只保存用户原文和可展示的回复。
class AIMessageHandler {
public:
    using WriteCallback = std::function<void(const std::string&)>;
    using Request = chat2Data::AiService::SendMessageRequest;

    /** @brief 复用业务层已初始化的 SDK 和服务发现信道，每次发送创建一个处理器。 */
    AIMessageHandler(std::shared_ptr<ai_chat_sdk::ChatSDK> sdk, std::shared_ptr<biterpc::SvcChannels> channels);
    /**
     * @brief 按场景完成普通对话、数据分析或邮件发送，按顺序保存业务消息。
     * @param request 业务层已核对归属和场景的请求副本。
     * @param writeChunk 推送正文增量，整轮完成标记由业务层统一发送。
     * @throws chat2Data::Chat2DataException 模型、SQL、服务调用、流式推送或消息保存失败。
     */
    void sendMessage(const Request& request, const WriteCallback& writeChunk);

private:
    /** @brief 普通对话由 SDK 自动保存问答，未收到完成回调时抛模型异常。 */
    void sendPlainMessage(const Request& request, const WriteCallback& writeChunk);

    /** @brief 请求文件服务按登录会话和文件 ID 获取本人工作表的实际表名，失败抛服务异常。 */
    std::vector<std::string> getExcelTableNames(const Request& request);

    /** @brief 拆分逗号分隔的表名，去除两端空白和重复项，保留首次出现的顺序。 */
    std::vector<std::string> getDatabaseTableNames(const std::string& names);

    /** @brief 逐表读取结构和最多五条样本，填入对应数据库的分析模板。RPC 失败抛异常。 */
    std::string buildAnalysisPrompt(const Request& request, const std::string& connectionId,
                                    const std::vector<std::string>& tables);

    /** @brief 仅给本轮模型传入提示词，返回累积回复，可选回调接收增量。回复不完整时抛异常。 */
    std::string sendModelMessage(const std::string& id, const std::string& prompt, const WriteCallback& onChunk);

    /** @brief 邮件标签内的指令为 sendEmail 时返回 true，允许标签前后带有说明文字。 */
    bool isEmailRequest(const std::string& response) const;

    /** @brief 提取唯一完整 SQL 标签内的语句，缺失或重复时抛提取异常。 */
    std::string extractSQL(const std::string& response) const;

    /** @brief 在指定连接执行校验后的单条语句，返回查询表格或影响行数，执行失败抛异常。 */
    Json::Value executeSQL(const Request& request, const std::string& connectionId, const std::string& sql);

    /** @brief 将用户原文、本轮任务和实际执行结果填入总结提示词。 */
    std::string buildSummaryPrompt(const std::string& message, const std::string& tasks, const Json::Value& result);

    /** @brief 合并总结和真实表格数据，返回带 CHART_DATA 标签的正文，模型格式错误抛异常。 */
    std::string buildChartData(const std::string& summary, const Json::Value& result);

    /** @brief 以历史分析标题、分析过程和总结构建邮件生成提示词。 */
    std::string buildEmailPrompt(const Json::Value& params);

    /** @brief 根据最近一次完整分析生成邮件，投递给登录用户，历史缺失或投递失败抛异常。 */
    void sendEmail(const Request& request, const WriteCallback& writeChunk);

    /** @brief 保存一条业务消息。失败记录具体阶段并抛异常，保留此前已经提交的消息。 */
    void saveMessage(const std::string& id, const std::string& role, const std::string& text,
                     const std::string& stage);

    std::shared_ptr<ai_chat_sdk::ChatSDK> _chatSDK;  // 当前服务的模型及会话存储。
    std::shared_ptr<biterpc::SvcChannels> _channels;  // 根据服务名获取可用节点。
};

}  // namespace aiService
