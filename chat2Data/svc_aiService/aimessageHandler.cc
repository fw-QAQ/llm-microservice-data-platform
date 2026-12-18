#include <algorithm>
#include <sstream>
#include <utility>

#include <ChatSDK.h>
#include <bite_scaffold/json_util.h>
#include <bite_scaffold/log.h>
#include <bite_scaffold/rpc.h>
#include <brpc/controller.h>
#include <jsoncpp/json/json.h>

#include "aimessageHandler.h"
#include "aiService.pb.h"
#include "dbService.pb.h"
#include "errorHandler.h"
#include "fileService.pb.h"
#include "notifyService.pb.h"
#include "prompts.h"
#include "promptTemplate.h"
#include "sqlValidator.h"
#include "userService.pb.h"
#include "../svc_dbService/dbConnMgr.h"

namespace aiService
{
    namespace
    {

        using chat2Data::Chat2DataException;
        using chat2Data::ErrorCode;
        using databaseService::SQLValidator;
        namespace db = chat2Data::DatabaseService;
        namespace file = chat2Data::fileService;
        namespace user = chat2Data::userService;
        namespace notify = chat2Data::notifyService;

        constexpr int SAMPLE_LIMIT = 5;
        constexpr char CHART_TYPES[] =
            "Table,BarChart,LineChart,PieChart,AreaChart,ColumnChart,DonutChart,ScatterChart,NumberDisplay";

        /** @brief 将提示词参数或图表转为单行 UTF-8 JSON。保留字符串内的换行转义，供前端直接解析。 */
        std::string jsonText(const Json::Value &value)
        {
            Json::StreamWriterBuilder writer;
            writer["indentation"] = "";
            writer["emitUTF8"] = true;
            return Json::writeString(writer, value);
        }

        /** @brief 返回两标记间的文本并去除首尾空白，标记不完整返回空串，由使用方决定是否必填。 */
        std::string tagContent(const std::string &text, const std::string &start, const std::string &end)
        {
            std::size_t pos = text.find(start);
            if (pos == std::string::npos)
            {
                return "";
            }
            pos += start.size();
            const std::size_t last = text.find(end, pos);
            return last == std::string::npos ? "" : SQLValidator::trim(text.substr(pos, last - pos));
        }

        /** @brief 按注册名选择 RPC 节点，调用期间由调用方持有信道，找不到可用节点抛依赖服务异常。 */
        std::shared_ptr<brpc::Channel> getChannel(biterpc::SvcChannels &channels, const std::string &name)
        {
            std::shared_ptr<brpc::Channel> channel = channels.getNode(name);
            if (!channel)
            {
                ERR("AI 未找到可用节点: service={}", name);
                throw Chat2DataException(ErrorCode::AI_DEPENDENCY_ERROR);
            }
            return channel;
        }

        /** @brief 区分通信错误和下游业务错误。通信失败抛依赖服务异常，业务失败保留原错误码。 */
        void checkResponse(const brpc::Controller &controller, int code, const std::string &method)
        {
            if (controller.Failed())
            {
                ERR("AI 调用失败: method={}, rpcCode={}", method, controller.ErrorCode());
                throw Chat2DataException(ErrorCode::AI_DEPENDENCY_ERROR);
            }
            if (code != 0)
            {
                throw Chat2DataException(static_cast<ErrorCode>(code));
            }
        }

    } // namespace

    AIMessageHandler::AIMessageHandler(std::shared_ptr<ai_chat_sdk::ChatSDK> sdk,
                                       std::shared_ptr<biterpc::SvcChannels> channels)
        : _chatSDK(std::move(sdk)), _channels(std::move(channels))
    {
    }

    void AIMessageHandler::sendMessage(const Request &request, const WriteCallback &writeChunk)
    {
        // 1.普通对话无需准备表结构或采样数据。
        if (request.chat_type() == "plain")
        {
            sendPlainMessage(request, writeChunk);
            return;
        }

        // 2.Excel 的表名只能来自文件服务，数据库对话使用用户选中的表。
        std::vector<std::string> tables;
        std::string connectionId;
        if (request.chat_type() == "excel")
        {
            tables = getExcelTableNames(request);
            connectionId = databaseService::EXCEL_DEFAULT_CONN_ID;
        }
        else
        {
            tables = getDatabaseTableNames(request.table_name());
            connectionId = request.db_connect_id();
        }
        if (tables.empty())
        {
            throw Chat2DataException(ErrorCode::AI_TABLE_NOT_FOUND);
        }
        const std::string &id = request.chat_session_id();
        INF("准备数据分析: chatSessionId={}, tables={}", id, tables.size());
        const std::string prompt = buildAnalysisPrompt(request, connectionId, tables);

        // 3.分析和 SQL 原样推送，前端根据 SQL 标签显示处理进度。邮件指令留在后端，避免提前提示成功。
        const std::string emailStart = "<EMAIL_START>";
        std::string pending;   // 暂存可能被拆成两段的邮件标签，例如 "<EMA" 和 "IL_START>"。
        bool internal = false; // true 表示已识别邮件指令，后续片段只交给后端。
        const std::string response = sendModelMessage(id, prompt, [&](const std::string &chunk)
                                                      {
        if (internal) {
            return;
        }
        pending += chunk;
        std::size_t count = pending.find(emailStart);
        internal = count != std::string::npos;
        if (!internal) {
            const std::size_t last = pending.rfind('<');
            if (last != std::string::npos && emailStart.find(pending.substr(last)) == 0) {
                count = last;
            }
        }
        if (count != 0) {
            writeChunk(pending.substr(0, count));
            pending.erase(0, count);
        } });

        // 4.邮件请求只使用已经保存的上一轮分析，不执行 SQL。
        if (isEmailRequest(response))
        {
            sendEmail(request, writeChunk);
            return;
        }

        // 5.校验器一次完成去注释、单语句和危险操作检查。只允许引用本次提供的表。
        //  excel_default 被不同用户共用，单凭连接 ID 无法确认某张表属于当前文件。
        const std::string sql = extractSQL(response);
        databaseService::SQLDialect dialect;
        if (request.db_type() == chat2Data::AiService::SQLITE)
        {
            dialect._type = databaseService::DBType::SQLITE;
            dialect._backslashEscapes = false;
        }
        const databaseService::SQLStatement statement = SQLValidator::validate(sql, dialect);
        if (statement._tables.empty())
        {
            throw Chat2DataException(ErrorCode::DB_ACCESS_DENIED);
        }
        for (const std::string &table : statement._tables)
        {
            if (std::find(tables.begin(), tables.end(), table) == tables.end())
            {
                throw Chat2DataException(ErrorCode::DB_ACCESS_DENIED);
            }
        }

        // 6.执行 SQL 后再总结。分析提示词没有写入历史，需要显式带上本轮的任务列表。
        const Json::Value result = executeSQL(request, connectionId, statement._sql);
        // SQL 只随本轮流式响应推送，历史消息仍只保存 SQL 标签之前的分析内容。
        const std::string analysis = response.substr(0, response.find("<SQL_START>"));
        const std::string tasks = tagContent(analysis, "<TASKS_START>", "<TASKS_END>");
        const std::string summaryPrompt = buildSummaryPrompt(request.message(), tasks, result);
        const std::string summary = sendModelMessage(id, summaryPrompt, writeChunk);

        // 7.图表与历史使用同一份最终数据。逐条保存，哪一步失败就记录哪一步。
        const std::string chart = buildChartData(summary, result);
        writeChunk(chart);
        saveMessage(id, "user", request.message(), "用户问题");
        saveMessage(id, "assistant", analysis, "分析正文");
        saveMessage(id, "assistant", chart, "总结和图表");
    }

    void AIMessageHandler::sendPlainMessage(const Request &request, const WriteCallback &writeChunk)
    {
        // 1.原有三参数接口会自动保存用户消息和完整回复。
        bool completed = false; // 只有 SDK 完成保存后才会回调 true。
        _chatSDK->sendMessageStream(request.chat_session_id(), request.message(),
                                    [&](const std::string &chunk, bool done)
                                    {
                                        if (!chunk.empty())
                                        {
                                            writeChunk(chunk);
                                        }
                                        completed = done;
                                    });

        // 2.SDK 出错时可能直接返回，不能把未完成的回复当作成功。
        if (!completed)
        {
            throw Chat2DataException(ErrorCode::AI_MODEL_RESPONSE_ERROR);
        }
    }

    std::vector<std::string> AIMessageHandler::getExcelTableNames(const Request &request)
    {
        // 1.用登录会话核对文件归属，文件服务返回已导入工作表的物理表名。
        const std::shared_ptr<brpc::Channel> channel = getChannel(*_channels, "FileService");
        file::FileService_Stub stub(channel.get());
        file::GetWorksheetDBTablesRequest query;
        query.set_session_id(request.session_id());
        query.set_request_id(request.request_id());
        query.set_file_id(request.file_id());
        file::GetWorksheetDBTablesResponse response;
        brpc::Controller controller;
        stub.GetWorksheetDBTables(&controller, &query, &response, nullptr);
        checkResponse(controller, response.error_code(), "GetWorksheetDBTables");

        // 2.按文件服务返回的工作表顺序准备模型上下文。
        const file::GetWorksheetDBTablesResult &result = response.result();
        return std::vector<std::string>(result.worksheet_dbtables().begin(), result.worksheet_dbtables().end());
    }

    std::vector<std::string> AIMessageHandler::getDatabaseTableNames(const std::string &names)
    {
        std::vector<std::string> tables;
        std::istringstream input(names);
        std::string table;
        // 同一张表只采样一次，避免重复向模型发送相同内容。
        while (std::getline(input, table, ','))
        {
            table = SQLValidator::trim(table);
            if (!table.empty() && std::find(tables.begin(), tables.end(), table) == tables.end())
            {
                tables.push_back(table);
            }
        }
        return tables;
    }

    std::string AIMessageHandler::buildAnalysisPrompt(const Request &request, const std::string &connectionId,
                                                      const std::vector<std::string> &tables)
    {
        // 1.每张表的结构和采样使用同一个连接。把表名写在对应内容前，避免多表同名列发生混淆。
        const std::shared_ptr<brpc::Channel> channel = getChannel(*_channels, "DataBaseService");
        db::DatabaseService_Stub stub(channel.get());
        std::string names;   // 所有数据表的名称
        std::string schemas; // 所有数据表的建表语句
        std::string samples; // 所有数据表的采样数据
        for (const std::string &table : tables)
        {
            db::GetTableStructRequest schema;
            schema.set_request_id(request.request_id());
            schema.set_session_id(request.session_id());
            schema.set_db_connect_id(connectionId);
            schema.set_table_name(table);
            db::GetTableStructResponse structure;
            brpc::Controller schemaController;
            stub.GetTableStruct(&schemaController, &schema, &structure, nullptr);
            checkResponse(schemaController, structure.error_code(), "GetTableStruct");
            // 将当前表名和建表语句追加到schems中
            schemas += table + ": " + structure.table_struct() + "\n";

            // 显式指定采样数量，数据库服务未指定时默认读取十行。
            db::GetSampleDataRequest sample;
            sample.set_request_id(request.request_id());
            sample.set_session_id(request.session_id());
            sample.set_db_connect_id(connectionId);
            sample.set_table_name(table);
            sample.set_limit(SAMPLE_LIMIT);
            db::GetSampleDataResponse data;
            brpc::Controller sampleController;
            stub.GetSampleData(&sampleController, &sample, &data, nullptr);
            checkResponse(sampleController, data.error_code(), "GetSampleData");
            samples += table + ": " + data.sample_data() + "\n";
            if (!names.empty())
            {
                names += ", ";
            }
            names += table;
        }

        // 2.Excel 默认连接使用 MySQL。登录凭据和数据库连接配置均不进入提示词。
        PromptTemplate prompt(ANALYSIS_PROMPT);
        // 设置各个变量的映射关系。
        prompt.setVariable("DataBase", request.db_type() == chat2Data::AiService::SQLITE ? "SQLite" : "MySQL");
        prompt.setVariable("table_name", names);
        prompt.setVariable("table_schema", schemas);
        prompt.setVariable("data_example", samples);
        prompt.setVariable("display_type", CHART_TYPES);
        prompt.setVariable("user_input", request.message());
        return prompt.getPrompt();
    }

    std::string AIMessageHandler::sendModelMessage(const std::string &id, const std::string &prompt,
                                                   const WriteCallback &onChunk)
    {
        // 1.分析、总结和邮件共用临时输入。回调中的 done 仅代表本次模型调用结束。
        std::string response;
        bool completed = false; // true 表示 SDK 已确认模型完整返回。
        _chatSDK->sendMessageStream(id, prompt, [&](const std::string &chunk, bool done)
                                    {
        response += chunk;
        if (onChunk && !chunk.empty()) {
            onChunk(chunk);
        }
        completed = done; }, false);

        // 2.丢失结束标记时，即使已经收到部分文本也不能执行其中的 SQL 或发送邮件。
        if (!completed)
        {
            throw Chat2DataException(ErrorCode::AI_MODEL_RESPONSE_ERROR);
        }
        return response;
    }

    bool AIMessageHandler::isEmailRequest(const std::string &response) const
    {
        const std::string command = tagContent(response, "<EMAIL_START>", "<EMAIL_END>");
        return command == "sendEmail";
    }

    std::string AIMessageHandler::extractSQL(const std::string &response) const
    {
        // 标签重复时不能只执行其中一部分。标签内部的多语句由 SQLValidator 统一检查。
        const std::string sql = tagContent(response, "<SQL_START>", "<SQL_END>");
        if (sql.empty() || response.find("<SQL_START>") != response.rfind("<SQL_START>") || response.find("<SQL_END>") != response.rfind("<SQL_END>"))
        {
            throw Chat2DataException(ErrorCode::AI_SQL_EXTRACT_ERROR);
        }
        return sql;
    }

    Json::Value AIMessageHandler::executeSQL(const Request &request, const std::string &connectionId,
                                             const std::string &sql)
    {
        // 1.超时后无法确认修改是否已经执行，关闭自动重试。副表的创建和改写由数据库服务完成。
        const std::shared_ptr<brpc::Channel> channel = getChannel(*_channels, "DataBaseService");
        db::DatabaseService_Stub stub(channel.get());
        db::ExecuteSQLRequest query;
        query.set_request_id(request.request_id());
        query.set_session_id(request.session_id());
        query.set_db_connect_id(connectionId);
        query.set_sql(sql);
        db::ExecuteSQLResponse response;
        brpc::Controller controller;
        controller.set_max_retry(0);
        stub.ExecuteSQL(&controller, &query, &response, nullptr);
        checkResponse(controller, response.error_code(), "ExecuteSQL");

        // 2.保持列名和每行单元格的位置一致。零行查询仍保留列名，修改操作单独提供影响行数。
        Json::Value result(Json::objectValue);
        result["columns"] = Json::arrayValue;
        result["rows"] = Json::arrayValue;
        if (!response.is_query())
        {
            result["affectedRows"] = response.affected_rows();
            return result;
        }
        for (const std::string &column : response.columns())
        {
            result["columns"].append(column);
        }
        for (const db::Row &row : response.rows())
        {
            Json::Value cells(Json::arrayValue);
            for (const std::string &cell : row.cells())
            {
                cells.append(cell);
            }
            result["rows"].append(std::move(cells));
        }
        return result;
    }

    std::string AIMessageHandler::buildSummaryPrompt(const std::string &message, const std::string &tasks,
                                                     const Json::Value &result)
    {
        PromptTemplate prompt(SUMMARY_PROMPT);
        prompt.setVariable("user_input", message);
        prompt.setVariable("tasks", tasks);
        prompt.setVariable("sql_result", jsonText(result));
        return prompt.getPrompt();
    }

    std::string AIMessageHandler::buildChartData(const std::string &summary, const Json::Value &result)
    {
        // 1.模型只负责解释结果并推荐图表，缺少总结或图表类型时不能显示为正常分析。
        Json::Value chart;
        std::string error;
        if (!bitejson::unserialize(summary, &chart, &error) || !chart.isObject() || !chart["summary"].isString() || !chart["chartType"].isString())
        {
            throw Chat2DataException(ErrorCode::AI_SUMMARY_ERROR);
        }

        // 2.只采用数据库的实际结果。当前单条 SQL 最多有一个结果集，兼容前端的第一张表和表列表。
        chart["data"] = result;
        chart["data"]["tables"] = Json::arrayValue;
        if (!result.isMember("affectedRows"))
        {
            chart["data"]["tables"].append(result);
        }
        return "<CHART_DATA>" + jsonText(chart) + "</CHART_DATA>";
    }

    std::string AIMessageHandler::buildEmailPrompt(const Json::Value &params)
    {
        PromptTemplate prompt(EMAIL_PROMPT);
        prompt.setVariable("user_input", params["question"].asString());
        prompt.setVariable("email_param", jsonText(params));
        return prompt.getPrompt();
    }

    void AIMessageHandler::sendEmail(const Request &request, const WriteCallback &writeChunk)
    {
        const std::string &id = request.chat_session_id();
        try
        {
            // 1.只向本人的注册邮箱发送。收件地址不传给模型，也不使用模型生成的地址。
            const std::shared_ptr<brpc::Channel> userChannel = getChannel(*_channels, "userService");
            user::UserService_Stub users(userChannel.get());
            user::GetUserInfoRequest query;
            query.set_request_id(request.request_id());
            query.set_user_id(request.user_id());
            query.set_session_id(request.session_id());
            user::GetUserInfoResponse profile;
            brpc::Controller userController;
            users.GetUserInfo(&userController, &query, &profile, nullptr);
            checkResponse(userController, profile.error_code(), "GetUserInfo");

            // 2.从后往前找同一轮中相邻的分析和图表。再次发送时跳过上一次的邮件状态。
            const std::shared_ptr<ai_chat_sdk::Session> session = _chatSDK->getSession(id);
            if (!session)
            {
                throw Chat2DataException(ErrorCode::AI_SESSION_READ_ERROR);
            }
            Json::Value params(Json::objectValue);
            const std::vector<ai_chat_sdk::Message> &messages = session->messages;
            for (std::size_t i = messages.size(); i >= 2; --i)
            {
                const ai_chat_sdk::Message &analysis = messages[i - 2];
                const ai_chat_sdk::Message &chart = messages[i - 1];
                if (analysis.role != "assistant" || chart.role != "assistant")
                {
                    continue;
                }
                const std::string data = tagContent(chart.content, "<CHART_DATA>", "</CHART_DATA>");
                const std::string title = tagContent(analysis.content, "<TITLE_START>", "<TITLE_END>");
                const std::string text = tagContent(analysis.content, "<ANALYSIS_START>", "<ANALYSIS_END>");
                Json::Value result;
                std::string error;
                if (!title.empty() && bitejson::unserialize(data, &result, &error) && result.isObject() && result["summary"].isString() && !result["summary"].asString().empty())
                {
                    params["question"] = title;
                    params["analysis"] = text;
                    params["summary"] = result["summary"];
                    break;
                }
            }
            if (params.empty())
            {
                throw Chat2DataException(ErrorCode::AI_EMAIL_HISTORY_ERROR);
            }

            // 3.邮件正文只传给通知服务。主题将写入邮件头，拒绝模型插入额外的头部行。
            const std::string response = sendModelMessage(id, buildEmailPrompt(params), WriteCallback());
            Json::Value mail;
            std::string error;
            if (!bitejson::unserialize(response, &mail, &error) || !mail.isObject() || !mail["subject"].isString() || !mail["content"].isString() || mail["subject"].asString().find_first_of("\r\n") != std::string::npos || mail["subject"].asString().empty() || mail["content"].asString().empty())
            {
                throw Chat2DataException(ErrorCode::AI_EMAIL_GENERATE_ERROR);
            }

            // 4.通知服务成功表示邮件已入队。超时后不重发，避免用户收到重复邮件。
            const std::shared_ptr<brpc::Channel> notifyChannel = getChannel(*_channels, "NotifyService");
            notify::NotifyService_Stub notifier(notifyChannel.get());
            notify::SendEmailRequest email;
            email.set_request_id(request.request_id());
            email.set_to_email(profile.result().user_info().email());
            email.set_subject(mail["subject"].asString());
            email.set_content(mail["content"].asString());
            notify::SendEmailResponse receipt;
            brpc::Controller controller;
            controller.set_max_retry(0);
            notifier.SendEmail(&controller, &email, &receipt, nullptr);
            checkResponse(controller, receipt.error_code(), "SendEmail");
        }
        catch (const Chat2DataException &error)
        {
            writeChunk("<EMAIL_START>邮件发送失败：" + chat2Data::error2String(error.getErrorCode()) + "<EMAIL_END>");
            throw;
        }

        // 5.不保存工具指令和 HTML，仅保留用户请求及结果。写入失败不能误报为投递失败。
        const std::string status = "<EMAIL_START>邮件发送成功，请注意查收<EMAIL_END>";
        writeChunk(status);
        saveMessage(id, "user", request.message(), "邮件请求");
        saveMessage(id, "assistant", status, "邮件处理结果");
    }

    void AIMessageHandler::saveMessage(const std::string &id, const std::string &role, const std::string &text,
                                       const std::string &stage)
    {
        // 每条消息独立提交，失败日志可定位这一轮已经写到哪个阶段。
        if (!_chatSDK->addMessage(id, ai_chat_sdk::Message(role, text)))
        {
            ERR("保存聊天消息失败: chatSessionId={}, stage={}", id, stage);
            throw Chat2DataException(ErrorCode::AI_MESSAGE_SAVE_ERROR);
        }
    }

} // namespace aiService
