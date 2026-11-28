#include "chat2ExcelServer.h"
#include "execlParser.h"
#include <ChatSDK.h>

#include <httplib.h>
#include <bite_scaffold/log.h>
#include <bite_scaffold/json_util.h>
#include <bite_scaffold/util.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>

namespace {
namespace fs = std::filesystem;

// 上传只接受文件名，拒绝路径及控制字符，保留中文等 UTF-8 文件名。
bool isExcelFileName(const std::string& fileName) {
    if (fileName.empty() || fileName.find_first_of("<>:\"/\\|?*") != std::string::npos
        || std::any_of(fileName.begin(), fileName.end(), [](unsigned char ch) {
            return ch < 32 || ch == 127;
        })) return false;
    std::string extension = fs::u8path(fileName).extension().u8string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
        [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return extension == ".xlsx";
}

// 媒体类型大小写不敏感，允许分号后的 Content-Type 参数。
bool isOctetStream(std::string contentType) {
    contentType = contentType.substr(0, contentType.find(';'));
    const auto begin = contentType.find_first_not_of(" \t");
    if (begin == std::string::npos) return false;
    contentType = contentType.substr(begin, contentType.find_last_not_of(" \t") - begin + 1);
    std::transform(contentType.begin(), contentType.end(), contentType.begin(),
        [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return contentType == "application/octet-stream";
}

// JSON 和上传媒体类型采用相同规则：忽略大小写及分号后的参数。
bool isJsonContentType(std::string contentType) {
    contentType = contentType.substr(0, contentType.find(';'));
    const auto begin = contentType.find_first_not_of(" \t");
    if (begin == std::string::npos) return false;
    contentType = contentType.substr(begin, contentType.find_last_not_of(" \t") - begin + 1);
    std::transform(contentType.begin(), contentType.end(), contentType.begin(),
        [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return contentType == "application/json";
}

// 原有构造方法保持可用；只从环境读取密钥，不输出密钥或用户数据。
Chat2ExcelServer::ModelConfig defaultModelConfig() {
    Chat2ExcelServer::ModelConfig config;
    if (const char* key = std::getenv("DEEPSEEK_API_KEY")) config.apiKey = key;
    return config;
}

// 错误响应沿用统一 JSON 结构；序列化失败时仍返回固定 JSON 错误体。
void replyJsonError(httplib::Response& response, int status, const char* message) {
    Json::Value result(Json::objectValue);
    result["success"] = false;
    result["error"] = message;
    std::string body;
    if (!bitejson::serialize(result, &body)) {
        status = 500;
        body = "{\"success\":false,\"error\":\"Cannot serialize error response\"}";
    }
    response.status = status;
    response.set_content(body, "application/json; charset=utf-8");
}

// 每次分析使用独立会话。共享所有权覆盖响应准备、流写入以及异常退出。
struct MessageSession {
    std::shared_ptr<ai_chat_sdk::ChatSDK> sdk;
    std::string sessionId;
    ~MessageSession() noexcept {
        try {
            if (sdk && !sessionId.empty() && !sdk->deleteSession(sessionId)) {
                ERR("Cannot release Excel analysis session");
            }
        } catch (...) {
            // 响应回收和异常展开期间不再抛出清理异常。
        }
    }
};

// 此异常只用于从同步 SDK 回调退出；不会继续读取上游或保存不完整的助手回复。
struct StreamCancelled {};

/** @brief 在 httplib 的写入线程中同步转发 SDK 片段，保证 DataSink 不跨线程存活。
 * 成功和可报告的模型失败均结束分块流；停服或断连直接取消，不再向失效连接写入。
 */
bool streamModelAnswer(const std::shared_ptr<MessageSession>& session,
                       const std::string& prompt,
                       const std::shared_ptr<std::atomic<bool>>& stopping,
                       httplib::DataSink& sink) {
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    writer["emitUTF8"] = true;
    auto write = [&](const std::string& event) {
        if ((stopping && stopping->load()) || !sink.is_writable()
            || !sink.write(event.data(), event.size())) throw StreamCancelled{};
    };
    auto writeValue = [&](const Json::Value& value, const char* prefix = "") {
        // 使用紧凑 JSON 编码，正确处理换行、引号和嵌入 NUL，不破坏 SSE 的事件边界。
        write(std::string(prefix) + "data: " + Json::writeString(writer, value) + "\n\n");
    };

    try {
        writeValue(Json::Value(""));
        bool completed = false;
        try {
            session->sdk->sendMessageStream(session->sessionId, prompt,
                [&](const std::string& chunk, bool last) {
                    if ((stopping && stopping->load()) || !sink.is_writable()) {
                        throw StreamCancelled{};
                    }
                    if (!chunk.empty()) writeValue(Json::Value(chunk));
                    if (last) completed = true;
                });
            // SDK 静默返回也视为失败；只有 SDK 确认完整生成并保存后才接受正常完成。
            if (!completed) throw std::runtime_error("ChatSDK stream did not complete");
        } catch (const StreamCancelled&) {
            throw;
        } catch (const std::exception& error) {
            ERR("Excel analysis stream failed: {}", error.what());
            Json::Value failure(Json::objectValue);
            failure["success"] = false;
            failure["error"] = "Model stream failed or was incomplete";
            writeValue(failure, "event: error\n");
        } catch (...) {
            ERR("Excel analysis stream failed with an unknown error");
            Json::Value failure(Json::objectValue);
            failure["success"] = false;
            failure["error"] = "Model stream failed";
            writeValue(failure, "event: error\n");
        }
        // 完成标记只写一次；失败时先发送 error 事件，再通知客户端本次流已结束。
        write("data: [DONE]\n\n");
        sink.done();
        return true;
    } catch (const StreamCancelled&) {
        INF("Excel analysis stream cancelled by disconnect or shutdown");
        return false;
    } catch (const std::exception& error) {
        ERR("Cannot write Excel analysis stream: {}", error.what());
        return false;
    } catch (...) {
        ERR("Cannot write Excel analysis stream");
        return false;
    }
}

// 上传事务失败时仅清理本请求独占创建的文件和空目录，不递归删除已有数据。
struct PendingUpload {
    fs::path directory;
    fs::path file;
    bool reserved = false;
    bool committed = false;
    ~PendingUpload() {
        if (!reserved || committed) return;
        std::error_code error;
        if (!file.empty()) fs::remove(file, error);
        fs::remove(directory, error);
    }
};
} // namespace

// 文件映射独立持有；启停不会清空，HTTP 回调也不需要访问外层 this。
struct Chat2ExcelServer::UploadState {
    explicit UploadState(const std::string& directory)
        : directory(fs::absolute(directory.empty()
              ? fs::u8path(CHAT2EXCEL_UPLOAD_DIRECTORY)
              : fs::u8path(directory)).lexically_normal()) {}
    fs::path directory;
    std::mutex filesMutex;
    std::int64_t lastFileId = 0;
    std::unordered_map<std::string, std::string> filePaths;
};

// 只在构造阶段初始化模型，运行期间配置不再改变；每次请求创建自己的 SDK 会话。
struct Chat2ExcelServer::ModelState {
    std::shared_ptr<ai_chat_sdk::ChatSDK> sdk;
};

// 每次启动持有独立的服务器及完成通知，分离线程不捕获外层 this。
struct Chat2ExcelServer::ServerRun {
    httplib::Server server;
    // 每次启动使用独立标记，旧线程结束时不会污染新一轮运行的状态。
    std::shared_ptr<std::atomic<bool>> stopping =
        std::make_shared<std::atomic<bool>>(false);
    std::promise<void> completion;
    std::future<void> finished = completion.get_future();
};

Chat2ExcelServer::Chat2ExcelServer(std::string address, int port, std::string uploadDirectory)
    : Chat2ExcelServer(std::move(address), port, std::move(uploadDirectory), defaultModelConfig()) {}

Chat2ExcelServer::Chat2ExcelServer(std::string address, int port, std::string uploadDirectory,
                                 const ModelConfig& modelConfig)
    : address(std::move(address)), port(port),
      uploadState(std::make_shared<UploadState>(uploadDirectory)),
      modelState(std::make_shared<ModelState>()) {
    if (this->address.empty() || port < 1 || port > 65535) {
        throw std::invalid_argument("Address must be nonempty and port must be 1..65535");
    }
    // 独立使用服务器类时提供日志后备；main 会在构造前配置 INFO 日志。
    static std::once_flag loggerFlag;
    std::call_once(loggerFlag, [] {
        if (!bitelog::g_logger) bitelog::g_logger = spdlog::default_logger();
    });
    if (modelConfig.endpoint.empty() || !std::isfinite(modelConfig.temperature)
        || modelConfig.temperature < 0 || modelConfig.temperature > 2 || modelConfig.maxTokens <= 0) {
        throw std::invalid_argument("Invalid DeepSeek endpoint, temperature or maxTokens");
    }
    if (modelConfig.apiKey.empty()) {
        WRN("DEEPSEEK_API_KEY is not configured; sendMessage will return 503");
        return;
    }
    // 分析请求彼此独立，无需持久化上传内容和提示词；会话仅存在于内存数据库中。
    auto sdk = std::make_shared<ai_chat_sdk::ChatSDK>(":memory:");
    auto config = std::make_shared<ai_chat_sdk::ApiConfig>();
    config->model_name = "deepseek-chat";
    config->api_key = modelConfig.apiKey;
    config->endpoint = modelConfig.endpoint;
    config->temperature = modelConfig.temperature;
    config->max_tokens = modelConfig.maxTokens;
    if (!sdk->initModels({config})) throw std::runtime_error("Cannot initialize deepseek-chat");
    modelState->sdk = std::move(sdk);
    INF("ChatSDK initialized for deepseek-chat");
}

Chat2ExcelServer::~Chat2ExcelServer() noexcept {
    try {
        stopServer();
    } catch (...) {
        // 析构不传播同步或日志异常；共享运行状态仍由后台线程持有。
    }
}

bool Chat2ExcelServer::startServer() {
    std::lock_guard<std::mutex> lock(lifecycleMutex);
    if (currentRun) {
        if (currentRun->server.is_running()) {
            WRN("HTTP server is already running at {}:{}", address, port);
            return false;
        }
        currentRun->finished.wait();
        currentRun.reset();
    }

    auto run = std::make_shared<ServerRun>();
    // 默认 httplib 会打开 SO_REUSEPORT；此服务需独占监听端口，不能共享流量。
    run->server.set_socket_options([](socket_t socket) {
        const int enabled = 1;
#ifdef _WIN32
        setsockopt(socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                   reinterpret_cast<const char*>(&enabled), sizeof(enabled));
#else
        setsockopt(socket, SOL_SOCKET, SO_REUSEADDR,
                   reinterpret_cast<const char*>(&enabled), sizeof(enabled));
#endif
    });
    bindRoutes(run->server, run->stopping);
    // 在线程内绑定，避免线程创建失败后留下仅绑定而未监听的套接字。
    std::thread worker([run, listenAddress = address, listenPort = port] {
        try {
            if (!run->server.listen(listenAddress, listenPort)) {
                ERR("HTTP listener failed at {}:{}", listenAddress, listenPort);
            }
        } catch (...) {
            // 不允许异常越过线程入口，否则会终止整个进程。
            try {
                ERR("HTTP listener terminated by an exception");
            } catch (...) {
                // 即使日志系统异常也要发送线程完成通知。
            }
        }
        // 启动前异常也能唤醒 wait_until_ready，避免启动调用永久等待。
        run->stopping->store(true);
        run->server.decommission();
        run->completion.set_value();
    });
    try {
        worker.detach();
    } catch (...) {
        run->server.wait_until_ready();
        run->stopping->store(true);
        run->server.stop();
        worker.join();
        throw;
    }

    run->server.wait_until_ready();
    if (!run->server.is_running()) {
        run->finished.wait();
        throw std::runtime_error("Cannot start HTTP server at " + address + ":" + std::to_string(port));
    }
    currentRun = std::move(run);
    INF("HTTP server started at {}:{}", address, port);
    return true;
}

void Chat2ExcelServer::stopServer() {
    std::lock_guard<std::mutex> lock(lifecycleMutex);
    if (!currentRun) {
        INF("HTTP server is not running");
        return;
    }
    // 健康回调读到停服标记后返回 503，无需与这里的生命周期锁互相等待。
    currentRun->stopping->store(true);
    if (!currentRun->server.is_running()) {
        INF("HTTP server is already stopped");
    } else {
        currentRun->server.stop();
    }
    // 等待 listen 完成，包括 httplib 工作队列的回收。
    currentRun->finished.wait();
    currentRun.reset();
    INF("HTTP server stopped");
}

bool Chat2ExcelServer::isRunning() const {
    std::lock_guard<std::mutex> lock(lifecycleMutex);
    return currentRun && currentRun->server.is_running();
}

void Chat2ExcelServer::setHealthy(bool healthy) noexcept {
    healthState->store(healthy);
}

std::optional<std::string> Chat2ExcelServer::getFilePath(const std::string& fileId) const {
    std::lock_guard<std::mutex> lock(uploadState->filesMutex);
    const auto found = uploadState->filePaths.find(fileId);
    if (found == uploadState->filePaths.end()) return std::nullopt;
    return found->second;
}

std::string Chat2ExcelServer::parseExcelFile(const std::string& fileId) const {
    try {
        if (fileId.empty()) throw std::invalid_argument("fileId cannot be empty");
        // 只在查询映射时持锁；耗时的文件读取及解析不阻塞其他上传请求。
        const auto filePath = getFilePath(fileId);
        if (!filePath) throw std::invalid_argument("Unknown uploaded fileId: " + fileId);

        const auto fileSize = fs::file_size(fs::u8path(*filePath));
        std::string result;
        if (fileSize > result.max_size()) {
            throw std::length_error("Excel file is too large to reserve result storage");
        }
        // .xlsx 是压缩格式，文件大小只作为初始容量估计，CSV 超出后正常自动扩容。
        result.reserve(static_cast<std::string::size_type>(fileSize));
        const auto worksheetNames = ExcelParser::getWorksheetNames(*filePath);
        for (std::size_t index = 0; index < worksheetNames.size(); ++index) {
            result += "worksheet";
            result += std::to_string(index + 1);
            result += ": ";
            result += worksheetNames[index];
            result += '\n';
            result += ExcelParser::getWorksheetData(*filePath, worksheetNames[index]);
        }
        INF("Excel parsed: id={}, worksheets={}, resultBytes={}",
            fileId, worksheetNames.size(), result.size());
        return result;
    } catch (const std::exception& error) {
        ERR("Cannot parse Excel file [{}]: {}", fileId, error.what());
        throw;
    }
}

std::string Chat2ExcelServer::buildPrompt(
    const std::string& filename, const std::string& excelData,
    const std::string& userQuestion) const {
    static constexpr std::string_view promptTemplate = R"PROMPT(## 角色定义
你是一个专业的Excel数据分析专家, 能够根据提供的Excel数据, 直接进行数据分析并给出具体的分析结果。

## 输出要求(必须严格遵守)
回答必须包含以下结构：

### 标题
用一句话(10-20字)提炼本次分析的核心结论或主题

### 分析结果
根据用户问题，直接展示数据分析得到的具体数值、统计结果、对比数据等。要求：
- 以表格或文本形式呈现主要数据结果
- 数据要具体、准确, 基于提供的Excel内容
- 如有排名, 给出具体排名列表
- 如有对比, 明确标注差异和特点

### 数据洞察
从分析结果中提炼3-5个关键发现或规律, 例如：
- 最高/最低表现的专业或班级
- 成绩分布的特点
- 异常或值得关注的数据点

### 总结与建议
- 综合概括本次分析的核心结论
- 基于数据提出1-2条具体可行的建议

## 重要约束
- 直接输出分析结果，以“已经为您完成分析，结果如下：”开头
- 所有数据必须从提供的Excel内容中提取计算
- 回答必须使用中文

## 数据上下文
excel文件名:{filename}

excel文件内容:{excelData}

## 用户问题
用户输入:{userQuestion}
)PROMPT";
    const std::array<std::pair<std::string_view, const std::string*>, 3> replacements{{
        {"{filename}", &filename},
        {"{excelData}", &excelData},
        {"{userQuestion}", &userQuestion}
    }};
    std::string prompt;
    // 预留模板与输入的空间，防止大段 Excel 数据插入后反复扩容；检查加法溢出。
    std::size_t capacity = promptTemplate.size();
    for (const auto& replacement : replacements) {
        if (replacement.second->size() > prompt.max_size() - capacity) {
            throw std::length_error("Prompt exceeds string capacity");
        }
        capacity += replacement.second->size();
    }
    prompt.reserve(capacity);

    // 只扫描原始模板，插入的文件名、数据和问题不会再参与占位符匹配。
    std::size_t literalBegin = 0;
    for (std::size_t position = 0; position < promptTemplate.size();) {
        bool replaced = false;
        if (promptTemplate[position] == '{') {
            for (const auto& replacement : replacements) {
                if (promptTemplate.substr(position, replacement.first.size()) == replacement.first) {
                    prompt.append(promptTemplate.data() + literalBegin, position - literalBegin);
                    prompt.append(*replacement.second);
                    position += replacement.first.size();
                    literalBegin = position;
                    replaced = true;
                    break;
                }
            }
        }
        if (!replaced) ++position;
    }
    prompt.append(promptTemplate.data() + literalBegin, promptTemplate.size() - literalBegin);
    return prompt;
}

void Chat2ExcelServer::handleUploadFile(
    const std::shared_ptr<UploadState>& uploads,
    const httplib::Request& request, httplib::Response& response) {
    try {
        if (request.get_param_value_count("fileName") != 1) {
            replyJsonError(response, 400, "Exactly one fileName parameter is required");
            return;
        }
        const auto fileName = request.get_param_value("fileName");
        if (!isExcelFileName(fileName)) {
            replyJsonError(response, 400, "fileName must be a plain .xlsx file name");
            return;
        }
        if (!isOctetStream(request.get_header_value("Content-Type"))) {
            replyJsonError(response, 415, "Content-Type must be application/octet-stream");
            return;
        }
        if (request.body.empty()) {
            replyJsonError(response, 400, "Excel file content cannot be empty");
            return;
        }

        // 同一互斥锁保护 ID 分配、落盘和映射提交，避免并发请求产生半成品映射。
        std::lock_guard<std::mutex> lock(uploads->filesMutex);
        PendingUpload pending;
        fs::create_directories(uploads->directory);
        std::string fileId;
        while (true) {
            const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            uploads->lastFileId = std::max<std::int64_t>(now, uploads->lastFileId + 1);
            fileId = std::to_string(uploads->lastFileId);
            pending.directory = uploads->directory / fileId;
            // 原子创建 ID 目录，保证重启、时钟回拨或其他进程上传也不会覆盖已有文件。
            if (fs::create_directory(pending.directory)) {
                pending.reserved = true;
                break;
            }
        }
        pending.file = pending.directory / fs::u8path(fileName);
        const auto filePath = pending.file.u8string();

        Json::Value result(Json::objectValue);
        result["success"] = true;
        result["result"]["fileId"] = fileId;
        std::string responseBody;
        if (!bitejson::serialize(result, &responseBody)) {
            throw std::runtime_error("Cannot serialize error response");
        }
        if (!biteutil::FUTIL::write(filePath, request.body)
            || fs::file_size(pending.file) != request.body.size()) {
            throw std::runtime_error("Cannot save complete Excel file");
        }
        response.set_content(responseBody, "application/json; charset=utf-8");
        INF("Excel upload saved: id={}, name={}, bytes={}", fileId, fileName, request.body.size());
        const auto inserted = uploads->filePaths.emplace(fileId, filePath);
        if (!inserted.second) throw std::runtime_error("Duplicate uploaded file ID");
        pending.committed = true;
        response.status = 200;
    } catch (const std::exception& error) {
        ERR("Excel upload failed: {}", error.what());
        replyJsonError(response, 500, "Cannot save Excel file");
    } catch (...) {
        ERR("Excel upload failed with an unknown error");
        replyJsonError(response, 500, "Cannot save Excel file");
    }
}

void Chat2ExcelServer::sendMessage(
    const httplib::Request& request, httplib::Response& response,
    const std::shared_ptr<std::atomic<bool>>& stopping) const {
    try {
        if (!isJsonContentType(request.get_header_value("Content-Type"))) {
            replyJsonError(response, 415, "Content-Type must be application/json");
            return;
        }
        Json::Value parameters;
        std::string error;
        if (!bitejson::unserialize(request.body, &parameters, &error) || !parameters.isObject()) {
            replyJsonError(response, 400, "Request body must be a JSON object");
            return;
        }
        if (!parameters["fileId"].isString() || !parameters["message"].isString()) {
            replyJsonError(response, 400, "fileId and message must be strings");
            return;
        }
        const auto fileId = parameters["fileId"].asString();
        const auto message = parameters["message"].asString();
        if (fileId.find_first_not_of(" \t\r\n") == std::string::npos
            || message.find_first_not_of(" \t\r\n") == std::string::npos) {
            replyJsonError(response, 400, "fileId and message cannot be empty");
            return;
        }
        const auto filePath = getFilePath(fileId);
        if (!filePath) {
            replyJsonError(response, 404, "Unknown uploaded fileId");
            return;
        }
        std::string excelData;
        try {
            excelData = parseExcelFile(fileId);
        } catch (const std::exception&) {
            replyJsonError(response, 422, "Cannot parse the uploaded Excel file");
            return;
        }
        auto prompt = buildPrompt(fs::u8path(*filePath).filename().u8string(), excelData, message);
        if (!modelState->sdk || stopping->load()) {
            replyJsonError(response, 503, "Analysis model is unavailable");
            return;
        }
        auto session = std::make_shared<MessageSession>();
        session->sdk = modelState->sdk;
        session->sessionId = session->sdk->createSession("deepseek-chat");
        if (session->sessionId.empty()) {
            replyJsonError(response, 500, "Cannot create an analysis session");
            return;
        }
        response.status = 200;
        response.set_header("Cache-Control", "no-cache");
        response.set_header("Connection", "keep-alive");
        response.set_header("X-Accel-Buffering", "no");
        response.set_chunked_content_provider("text/event-stream",
            [session, prompt = std::move(prompt), stopping, started = false]
            (std::size_t, httplib::DataSink& sink) mutable {
                // SDK 为同步回调接口；整次调用留在当前写入线程，不能重复发起模型请求。
                if (started) return false;
                started = true;
                return streamModelAnswer(session, prompt, stopping, sink);
            });
        INF("Prepared Excel analysis stream for fileId={}", fileId);
    } catch (const std::exception& error) {
        ERR("Cannot prepare Excel analysis: {}", error.what());
        replyJsonError(response, 500, "Cannot prepare Excel analysis");
    } catch (...) {
        ERR("Cannot prepare Excel analysis");
        replyJsonError(response, 500, "Cannot prepare Excel analysis");
    }
}

void Chat2ExcelServer::bindRoutes(
    httplib::Server& server,
    const std::shared_ptr<std::atomic<bool>>& stopping) {
    // 使用 CMake 写入的绝对路径，启动位置变化不会影响 build/www 的静态页面。
    if (!server.set_mount_point("/", CHAT2EXCEL_WEB_DIRECTORY)) {
        throw std::runtime_error("Cannot mount web directory: " CHAT2EXCEL_WEB_DIRECTORY);
    }
    server.set_file_extension_and_mimetype_mapping("html", "text/html; charset=utf-8");
    server.set_file_extension_and_mimetype_mapping("css", "text/css; charset=utf-8");
    server.set_file_extension_and_mimetype_mapping("js", "application/javascript; charset=utf-8");
    // 仅使用 httplib 自身的原子监听状态及共享标记，不调用会拿启停锁的 isRunning。
    // httplib 在工作队列结束前保持 server 存活；健康回调不捕获外层 this。
    auto* httpServer = &server;
    const auto healthHandler = [httpServer, state = healthState, stopping](
            const httplib::Request&, httplib::Response& response) {
            const bool healthy = !stopping->load()
                && state->load() && httpServer->is_running();
            response.status = healthy ? 200 : 503;
            response.set_content(
                healthy ? "{\"status\":\"healthy\"}" : "{\"status\":\"unhealthy\"}",
                "application/json; charset=utf-8");
        };
    server.Get("/health", healthHandler);
    server.Get("/api/health", healthHandler);
    server.Post("/api/uploadFile",
        [uploads = uploadState](const httplib::Request& request, httplib::Response& response) {
            handleUploadFile(uploads, request, response);
        });
    // 析构首先 stopServer 并等待处理中的请求；this 只用于同步准备响应。
    // 后续流写入仅捕获独立持有的 SDK 会话、提示词及本轮停服标记。
    server.Post("/api/sendMessage",
        [this, stopping](const httplib::Request& request, httplib::Response& response) {
            sendMessage(request, response, stopping);
        });
}
