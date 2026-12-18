#include <chrono>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <bite_scaffold/log.h>
#include <gflags/gflags.h>

#include "aiServer.h"
#include "aiServiceBuilder.h"

// RPC 服务注册及监听配置。
DEFINE_int32(listen_port, 9006, "AI RPC 监听端口");
DEFINE_string(service_name, "AiService", "AI 子服务注册名称");
DEFINE_string(service_addr, "172.18.0.6:9006", "向其他服务公布的 host:port 地址");
DEFINE_string(etcd_addr, "http://dev-etcd:2379", "服务注册与发现地址");
//MySQL设置
DEFINE_string(mysql_host, "dev-mysql", "MySQL 主机");
DEFINE_int32(mysql_port, 3306, "MySQL 端口");
DEFINE_string(mysql_user, "root", "MySQL 用户");
DEFINE_string(mysql_password, "", "MySQL 密码，可用 --fromenv=mysql_password 提供");
DEFINE_string(mysql_database, "chat2Data", "已经手动创建固定表的业务数据库");
//Redis设置
DEFINE_string(redis_host, "dev-redis", "Redis 主机");
DEFINE_int32(redis_port, 6379, "Redis 端口");
DEFINE_string(redis_user, "default", "Redis ACL 用户");
DEFINE_string(redis_password, "", "Redis 密码，可用 --fromenv=redis_password 提供");
DEFINE_int32(redis_db, 0, "Redis 数据库索引");
DEFINE_string(chat_db, "aiChat.db", "ChatSDK 持久化 SQLite 路径");
DEFINE_string(deepseek_key, "", "DeepSeek 密钥，默认从对应的 FLAGS_* 环境变量读取");
DEFINE_string(gpt_key, "", "ChatGPT 密钥，默认从对应的 FLAGS_* 环境变量读取");
DEFINE_string(gpt_endpoint, "", "ChatGPT 服务地址");
DEFINE_string(qwen_key, "", "Qwen 密钥，默认从对应的 FLAGS_* 环境变量读取");
DEFINE_string(ollama_model, "qwen2.5:7b", "本地模型名称，留空禁用");
DEFINE_string(ollama_endpoint, "http://192.168.88.1:11434", "Ollama 服务地址");
DEFINE_bool(log_async, false, "是否使用异步日志");
DEFINE_int32(log_level, 2, "日志级别，0~6");
DEFINE_string(log_format, "[%H:%M:%S][%-7l]: %v", "bitelog 日志格式");
DEFINE_string(log_path, "stdout", "日志输出位置");

namespace {

static volatile std::sig_atomic_t exitSignal = 0;

/** @brief 记录退出信号编号，避免在信号处理期间操作日志或服务器。 */
void handleExitSignal(int signalNumber) {
    // 信号处理仅记录标志，回收和日志由主线程完成。
    exitSignal = signalNumber;
}

}  // namespace

/** @brief 解析启动参数并运行 AI 服务，正常退出返回成功，初始化或运行失败返回失败。 */
int main(int argc, char* argv[]) {
    try {
        //1.使用 gflags 自带的 flagfile/fromenv 读取配置，先初始化项目日志
        gflags::SetUsageMessage("chat2Data AI RPC 服务");
#if defined(__SANITIZE_ADDRESS__)
        gflags::SetCommandLineOptionWithMode("usercode_in_pthread", "true", gflags::SET_FLAGS_DEFAULT);
#endif
        gflags::ParseCommandLineFlags(&argc, &argv, true);
        // 解析完命令行再读取模型环境变量，避免 --help 打印自动加载的密钥。
        // 只补充未指定的参数，保留命令行、配置文件和 --fromenv 设置的值。
        const std::vector<std::string> modelFlags = {"deepseek_key", "gpt_key", "gpt_endpoint", "qwen_key"};
        for (const std::string& name : modelFlags) {
            const std::string variable = "FLAGS_" + name;
            const char* value = std::getenv(variable.c_str());
            if (value) {
                gflags::SetCommandLineOptionWithMode(name.c_str(), value, gflags::SET_FLAG_IF_DEFAULT);
            }
        }
        if (FLAGS_log_level < 0 || FLAGS_log_level > 6) {
            throw std::invalid_argument("log_level 必须在 0~6 范围内");
        }
        bitelog::log_settings logSettings;
        logSettings.async = FLAGS_log_async;
        logSettings.level = FLAGS_log_level;
        logSettings.format = FLAGS_log_format;
        logSettings.path = FLAGS_log_path;
        bitelog::bitelog_init(logSettings);
    } catch (const std::exception& error) {
        std::cerr << "AI 服务日志初始化失败: " << error.what() << '\n';
        return EXIT_FAILURE;
    }

    try {
        //2.只组织配置，连接参数和运行限制分别由既有工厂和业务对象检查
        biteodb::mysql_settings mysql;
        mysql.host = FLAGS_mysql_host;
        mysql.port = static_cast<unsigned int>(FLAGS_mysql_port);
        mysql.user = FLAGS_mysql_user;
        mysql.passwd = FLAGS_mysql_password;
        mysql.db = FLAGS_mysql_database;
        biteredis::redis_settings redis;
        redis.host = FLAGS_redis_host;
        redis.port = FLAGS_redis_port;
        redis.user = FLAGS_redis_user;
        redis.passwd = FLAGS_redis_password;
        redis.db = FLAGS_redis_db;
        //3.模型名使用 SDK 已注册的名称，未配置密钥时跳过对应的在线模型。
        std::vector<std::shared_ptr<ai_chat_sdk::Config>> models;
        if (!FLAGS_deepseek_key.empty()) {
            std::shared_ptr<ai_chat_sdk::ApiConfig> model = std::make_shared<ai_chat_sdk::ApiConfig>();
            model->model_name = "deepseek-flash";
            model->api_key.swap(FLAGS_deepseek_key);
            models.push_back(model);
        }
        if (!FLAGS_gpt_key.empty()) {
            std::shared_ptr<ai_chat_sdk::ApiConfig> model = std::make_shared<ai_chat_sdk::ApiConfig>();
            model->model_name = "gpt-6-sol";
            model->api_key.swap(FLAGS_gpt_key);
            model->endpoint = FLAGS_gpt_endpoint;
            models.push_back(model);
        }
        if (!FLAGS_qwen_key.empty()) {
            std::shared_ptr<ai_chat_sdk::ApiConfig> model = std::make_shared<ai_chat_sdk::ApiConfig>();
            model->model_name = "qwen3.8-flash";
            model->api_key.swap(FLAGS_qwen_key);
            models.push_back(model);
        }
        if (!FLAGS_ollama_model.empty()) {
            std::shared_ptr<ai_chat_sdk::OllamaConfig> model = std::make_shared<ai_chat_sdk::OllamaConfig>();
            model->model_name = FLAGS_ollama_model;
            model->model_desc = "Ollama 本地模型";
            model->endpoint = FLAGS_ollama_endpoint;
            models.push_back(model);
        }
        // 清除 gflags 的默认值副本，避免通过调试页面看到启动凭据。
        for (const std::string& name : std::vector<std::string>{"deepseek_key", "gpt_key", "qwen_key"}) {
            gflags::SetCommandLineOptionWithMode(name.c_str(), "", gflags::SET_FLAGS_DEFAULT);
        }
        gflags::SetCommandLineOptionWithMode("mysql_password", "", gflags::SET_FLAGS_DEFAULT);
        gflags::SetCommandLineOptionWithMode("redis_password", "", gflags::SET_FLAGS_DEFAULT);
        FLAGS_mysql_password.clear();
        FLAGS_redis_password.clear();
        aiService::RegisterCenterConfig registry;
        registry._etcdAddr = FLAGS_etcd_addr;
        registry._serviceName = FLAGS_service_name;
        registry._serviceAddr = FLAGS_service_addr;

        //4.构建器初始化 SDK 和连接、启动 RPC、初始化发现并注册
        if (std::signal(SIGINT, handleExitSignal) == SIG_ERR
            || std::signal(SIGTERM, handleExitSignal) == SIG_ERR) {
            throw std::runtime_error("AI 服务退出信号处理初始化失败");
        }
        aiService::AIServiceBuilder builder;
        std::shared_ptr<aiService::AIServiceServer> server = builder.setMysqlConfig(mysql).setRedisConfig(redis)
            .setPort(FLAGS_listen_port).setRegisterCenterConfig(registry).setEtcdAddr(FLAGS_etcd_addr)
            .setChatSDKConfig(FLAGS_chat_db, models).build();
        server->start();

        //5.等待退出请求，作用域退出时先等待 RPC，再释放各项依赖
        static constexpr auto EXIT_POLL_INTERVAL = std::chrono::milliseconds(100);
        while (exitSignal == 0 && server->isRunning()) {
            std::this_thread::sleep_for(EXIT_POLL_INTERVAL);
        }
        return exitSignal == 0 ? EXIT_FAILURE : EXIT_SUCCESS;
    } catch (const std::exception& error) {
        ERR("AI 服务启动或运行失败: reason={}", error.what());
        return EXIT_FAILURE;
    }
}
