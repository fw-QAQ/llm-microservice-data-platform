#include "chat2ExcelServer.h"

#include <OpenXLSX/OpenXLSX.hpp>
#include <bite_scaffold/json_util.h>
#include <bite_scaffold/util.h>
#include <gflags/gflags.h>
#include <gtest/gtest.h>
#include <httplib.h>

#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

DECLARE_string(host);
DECLARE_int32(port);

namespace {
namespace fs = std::filesystem;

// 用紧凑 JSON 构造上游 SSE，模拟本地模型接口，不需要真实密钥或外部网络。
std::string modelEvent(const std::string& text) {
    Json::Value root(Json::objectValue);
    root["choices"][0]["delta"]["content"] = text;
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    return "data: " + Json::writeString(writer, root) + "\n\n";
}

// 保存本地模拟响应和上游请求；互斥锁避免 HTTP 工作线程与断言线程竞争。
class SendMessageTest : public ::testing::Test {
protected:
    void SetUp() override {
        for (int attempt = 0; attempt < 8 && !ownsRoot; ++attempt) {
            root = fs::temp_directory_path() / ("chat2excel-message-test-" + biteutil::Random::code());
            ownsRoot = fs::create_directory(root);
        }
        ASSERT_TRUE(ownsRoot);
        upstream.Post("/chat/completions", [this](const httplib::Request& request,
                                                  httplib::Response& response) {
            ++modelCalls;
            std::lock_guard<std::mutex> lock(mockMutex);
            capturedRequest = request.body;
            response.status = upstreamStatus;
            response.set_content(upstreamBody, "text/event-stream");
        });
        const int upstreamPort = upstream.bind_to_any_port(FLAGS_host);
        ASSERT_GT(upstreamPort, 0);
        upstreamThread = std::thread([this] { upstream.listen_after_bind(); });
        upstream.wait_until_ready();

        httplib::Server reservation;
        port = FLAGS_port == 0 ? reservation.bind_to_any_port(FLAGS_host)
            : (reservation.bind_to_port(FLAGS_host, FLAGS_port) ? FLAGS_port : -1);
        ASSERT_GT(port, 0);
        std::thread reservationThread([&reservation] { reservation.listen_after_bind(); });
        reservation.wait_until_ready();
        reservation.stop();
        reservationThread.join();

        config.apiKey = "local-mock-key";
        config.endpoint = "http://" + FLAGS_host + ":" + std::to_string(upstreamPort);
        startServer(config);
        // 有效工作簿通过真实上传接口登记，消息接口不会直接接受磁盘路径。
        const auto sample = root / "sample.xlsx";
        OpenXLSX::XLDocument document;
        document.create(sample.string(), false);
        auto sheet = document.workbook().worksheet("Sheet1");
        sheet.cell("A1").value() = "name";
        sheet.cell("B1").value() = "score";
        sheet.cell("A2").value() = "Alice";
        sheet.cell("B2").value() = 90;
        document.save();
        document.close();
        std::string bytes;
        ASSERT_TRUE(biteutil::FUTIL::read(sample.string(), bytes));
        fileId = upload(bytes, "scores.xlsx");
        ASSERT_FALSE(fileId.empty());
    }

    void TearDown() override {
        server.reset();
        upstream.stop();
        if (upstreamThread.joinable()) upstreamThread.join();
        if (ownsRoot) {
            std::error_code error;
            fs::remove_all(root, error);
        }
    }

    void startServer(const Chat2ExcelServer::ModelConfig& options) {
        server = std::make_unique<Chat2ExcelServer>(FLAGS_host, port, (root / "uploads").string(), options);
        if (!server->startServer()) throw std::runtime_error("Cannot start message test server");
    }

    std::string upload(const std::string& bytes, const std::string& name) {
        httplib::Client client(FLAGS_host, port);
        client.set_read_timeout(5);
        auto result = client.Post("/api/uploadFile?fileName=" + name, bytes, "application/octet-stream");
        if (!result || result->status != 200) throw std::runtime_error("Cannot upload message fixture");
        Json::Value value;
        std::string error;
        if (!bitejson::unserialize(result->body, &value, &error)) throw std::runtime_error(error);
        return value["result"]["fileId"].asString();
    }

    httplib::Result post(const std::string& body, const char* type = "application/json") {
        httplib::Client client(FLAGS_host, port);
        client.set_read_timeout(5);
        client.set_keep_alive(true);
        return client.Post("/api/sendMessage", body, type);
    }

    httplib::Result analyze(const std::string& id) {
        Json::Value request(Json::objectValue);
        request["fileId"] = id;
        request["message"] = u8"请分析成绩";
        Json::StreamWriterBuilder writer;
        return post(Json::writeString(writer, request));
    }

    fs::path root;
    bool ownsRoot = false;
    int port = 0;
    std::string fileId;
    httplib::Server upstream;
    std::thread upstreamThread;
    std::unique_ptr<Chat2ExcelServer> server;
    Chat2ExcelServer::ModelConfig config;
    std::atomic<int> modelCalls{0};
    std::mutex mockMutex;
    int upstreamStatus = 200;
    std::string upstreamBody;
    std::string capturedRequest;
};

// 输入非法 JSON、缺失/非字符串/空白字段和错误媒体类型，预期拒绝且不调用模型。
TEST_F(SendMessageTest, RejectsInvalidParametersBeforeCallingModel) {
    const std::vector<std::string> bodies = {
        "{", "[]", "null", "{}", R"({"fileId":12,"message":"question"})",
        R"({"fileId":"id","message":false})", R"({"fileId":"","message":"question"})",
        R"({"fileId":"id","message":" \n\t"})"
    };
    for (const auto& body : bodies) {
        SCOPED_TRACE(body);
        auto result = post(body);
        ASSERT_TRUE(result);
        EXPECT_EQ(result->status, 400);
        EXPECT_NE(result->get_header_value("Content-Type").find("application/json"), std::string::npos);
    }
    auto wrongType = post("{}", "text/plain");
    ASSERT_TRUE(wrongType);
    EXPECT_EQ(wrongType->status, 415);
    EXPECT_EQ(modelCalls.load(), 0);
}

// 输入未登记 ID 和已上传的损坏工作簿，预期分别返回 404/422，均不发起模型请求。
TEST_F(SendMessageTest, RejectsUnknownAndCorruptExcelFiles) {
    auto unknown = analyze("unknown-file-id");
    ASSERT_TRUE(unknown);
    EXPECT_EQ(unknown->status, 404);
    auto corrupt = analyze(upload("not-a-workbook", "corrupt.xlsx"));
    ASSERT_TRUE(corrupt);
    EXPECT_EQ(corrupt->status, 422);
    EXPECT_EQ(modelCalls.load(), 0);
}

// 输入有效工作簿并模拟中文、引号、换行和 NUL 片段，预期 JSON 字符串 SSE、正确提示词和唯一结束标记。
TEST_F(SendMessageTest, StreamsEscapedChunksWithPromptAndSingleDoneMarker) {
    const std::string chunk = std::string(u8"分析\n\"成绩\"\n") + std::string("a\0b", 3);
    {
        std::lock_guard<std::mutex> lock(mockMutex);
        upstreamBody = modelEvent(chunk) + "data: [DONE]\n\n";
    }
    auto result = analyze(fileId);
    ASSERT_TRUE(result);
    ASSERT_EQ(result->status, 200);
    EXPECT_EQ(result->get_header_value("Content-Type"), "text/event-stream");
    EXPECT_EQ(result->get_header_value("Cache-Control"), "no-cache");
    EXPECT_EQ(result->get_header_value("Connection"), "keep-alive");
    EXPECT_EQ(result->get_header_value("Transfer-Encoding"), "chunked");
    EXPECT_FALSE(result->has_header("Content-Length"));
    EXPECT_EQ(result->body.find("event: error"), std::string::npos);
    std::vector<std::string> decoded;
    std::size_t begin = 0;
    int doneCount = 0;
    while (begin < result->body.size()) {
        const auto end = result->body.find("\n\n", begin);
        ASSERT_NE(end, std::string::npos);
        const auto event = result->body.substr(begin, end - begin);
        ASSERT_EQ(event.find("data: "), 0U);
        const auto data = event.substr(6);
        if (data == "[DONE]") {
            ++doneCount;
            EXPECT_EQ(end + 2, result->body.size());
        } else {
            Json::Value value;
            std::string error;
            ASSERT_TRUE(bitejson::unserialize(data, &value, &error));
            ASSERT_TRUE(value.isString());
            decoded.push_back(value.asString());
        }
        begin = end + 2;
    }
    EXPECT_EQ(doneCount, 1);
    ASSERT_EQ(decoded.size(), 2U);
    EXPECT_TRUE(decoded[0].empty());
    EXPECT_EQ(decoded[1], chunk);
    EXPECT_EQ(modelCalls.load(), 1);
    std::lock_guard<std::mutex> lock(mockMutex);
    Json::Value request;
    std::string error;
    ASSERT_TRUE(bitejson::unserialize(capturedRequest, &request, &error));
    EXPECT_EQ(request["model"].asString(), "deepseek-chat");
    EXPECT_TRUE(request["stream"].asBool());
    EXPECT_DOUBLE_EQ(request["temperature"].asDouble(), config.temperature);
    EXPECT_EQ(request["max_tokens"].asInt(), config.maxTokens);
    const auto prompt = request["messages"][0]["content"].asString();
    EXPECT_NE(prompt.find(u8"excel文件名:scores.xlsx"), std::string::npos);
    EXPECT_NE(prompt.find("Alice,90"), std::string::npos);
    EXPECT_NE(prompt.find(u8"用户输入:请分析成绩"), std::string::npos);
}

// 模拟上游 HTTP 失败，预期 SSE error 事件明确报告失败，并正常终止分块响应。
TEST_F(SendMessageTest, ReportsModelHttpFailureInsideStream) {
    {
        std::lock_guard<std::mutex> lock(mockMutex);
        upstreamStatus = 502;
        upstreamBody = "upstream unavailable";
    }
    auto result = analyze(fileId);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->status, 200);
    EXPECT_NE(result->body.find("event: error\ndata: "), std::string::npos);
    const auto done = result->body.find("data: [DONE]\n\n");
    ASSERT_NE(done, std::string::npos);
    EXPECT_EQ(result->body.find("data: [DONE]\n\n", done + 1), std::string::npos);
}

// 模拟只返回部分文本但没有上游 [DONE]，预期保留已发片段并显式报告流不完整。
TEST_F(SendMessageTest, ReportsTruncatedModelResponse) {
    {
        std::lock_guard<std::mutex> lock(mockMutex);
        upstreamBody = modelEvent("partial answer");
    }
    auto result = analyze(fileId);
    ASSERT_TRUE(result);
    EXPECT_NE(result->body.find("partial answer"), std::string::npos);
    EXPECT_NE(result->body.find("event: error\ndata: "), std::string::npos);
    EXPECT_NE(result->body.find("data: [DONE]\n\n"), std::string::npos);
}

// 显式使用空密钥配置并重新上传有效文件，预期返回 503，不访问本地模拟模型。
TEST_F(SendMessageTest, MissingApiKeyReturnsServiceUnavailable) {
    server.reset();
    auto missingKey = config;
    missingKey.apiKey.clear();
    startServer(missingKey);
    std::string bytes;
    ASSERT_TRUE(biteutil::FUTIL::read((root / "sample.xlsx").string(), bytes));
    auto result = analyze(upload(bytes, "sample.xlsx"));
    ASSERT_TRUE(result);
    EXPECT_EQ(result->status, 503);
    EXPECT_EQ(modelCalls.load(), 0);
}
} // namespace
