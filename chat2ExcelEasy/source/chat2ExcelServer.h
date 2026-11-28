#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace httplib { class Server; struct Request; struct Response; }

/**
 * @brief 提供 Excel 上传、解析和大模型 SSE 分析，管理 HTTP 服务及后台线程生命周期。
 * 生命周期操作可从不同线程调用；调用方须保证对象销毁时不再有其他调用。
 * 服务线程与主线程分离，停止和析构会等待正在处理的请求结束。
 */
class Chat2ExcelServer {
public:
    /** @brief 仅配置 deepseek-chat；密钥为空时保留文件服务，消息接口返回 503。 */
    struct ModelConfig {
        std::string apiKey;
        std::string endpoint = "https://api.deepseek.com";
        double temperature = 0.7;
        int maxTokens = 2048;
    };

    /** @brief 初始化服务器配置，不占用端口。
     * @param address 监听地址，默认 0.0.0.0。
     * @param port 监听端口，范围 1..65535，默认 9000。
     * @param uploadDirectory 上传根目录；空值使用 CMake 配置的项目 source/excelFile。
     *        可传独立目录隔离测试数据，实际目录在首次有效上传时创建。
     * @throws std::invalid_argument 地址为空或端口越界。
     * @throws std::exception 日志或内存初始化失败。
     */
    explicit Chat2ExcelServer(std::string address = "0.0.0.0", int port = 9000,
                              std::string uploadDirectory = "");

    /** @brief 使用显式模型配置初始化 ChatSDK，不发起模型请求；原三参数构造读取
     *         DEEPSEEK_API_KEY 环境变量，使用默认 endpoint、temperature、maxTokens。
     * @param modelConfig API 密钥、服务地址、温度（0..2）及最大输出 token 数（正整数）。
     * @param address/port/uploadDirectory 与原构造方法相同。
     * @throws std::invalid_argument HTTP 或模型配置不合法。
     * @throws std::exception SDK、内存数据库或日志初始化失败。
     */
    Chat2ExcelServer(std::string address, int port, std::string uploadDirectory,
                     const ModelConfig& modelConfig);

    /** @brief 停止服务并等待后台线程结束；不抛出异常。 */
    ~Chat2ExcelServer() noexcept;
    Chat2ExcelServer(const Chat2ExcelServer&) = delete;
    Chat2ExcelServer& operator=(const Chat2ExcelServer&) = delete;

    /** @brief 绑定路由、占用端口，并启动分离的后台线程。
     * @return 已开始监听返回 true，重复启动记录日志并返回 false。
     * @throws std::runtime_error 地址/端口绑定失败或监听启动失败。
     * @throws std::exception 内存、日志或线程创建失败。
     */
    bool startServer();

    /** @brief 停止监听并等待后台线程及当前请求结束；重复停止仅记录日志。
     * @throws std::exception 同步操作或日志系统发生错误。
     */
    void stopServer();

    /** @brief 查询当前是否正在监听，不保证查询后状态保持不变。
     * @return 正在监听为 true，其他状态为 false。
     * @throws std::system_error 无法获取互斥锁。
     */
    bool isRunning() const;

    /** @brief 由业务模块上报健康状态，独立于 HTTP 监听及启停锁。
     * @param healthy true 表示业务可用，false 表示业务故障或尚未就绪。
     *        默认 true；可在启动前设置，停服/重启不会自动清除故障标记。
     *        不自动探测数据库等外部依赖，由业务层根据检查结果更新。
     * @throws 无；只更新共享的原子状态。
     */
    void setHealthy(bool healthy) noexcept;

    /** @brief 按已上传文件 ID 获取其绝对路径，供后续 Excel 解析使用。
     * @param fileId 上传响应中的文件标识。
     * @return 已登记的绝对路径；找不到时返回 std::nullopt。
     *         映射在同一实例停服/重启后保留，重新创建实例不会自动恢复映射。
     * @throws std::exception 互斥锁或字符串分配失败。
     */
    std::optional<std::string> getFilePath(const std::string& fileId) const;

    /** @brief 按上传文件 ID 读取全部 worksheet，拼接为供后续分析使用的文本。
     * @param fileId 当前实例中已成功上传的文件 ID，不接受直接文件路径。
     * @return 按工作簿顺序输出 worksheet1: 表名、换行、该表完整 CSV，
     *         然后紧接下一张表；CSV 的列头、转义及行尾保持 ExcelParser 的格式。
     * @throws std::invalid_argument fileId 为空或未登记。
     * @throws std::filesystem::filesystem_error 文件已丢失或无法读取文件大小。
     * @throws std::length_error 文件大小超过字符串容量上限。
     * @throws std::exception 工作簿损坏、工作表解析失败或内存分配失败。
     *         解析失败会记录日志并继续抛出异常，不返回不完整的数据。
     */
    std::string parseExcelFile(const std::string& fileId) const;

    /** @brief 按第七个文档中的固定模板构建完整的中文 Excel 分析提示词。
     * @param filename Excel 原始文件名，按原样填入 {filename}。
     * @param excelData 已解析的全部 worksheet 文本，按原样填入 {excelData}。
     * @param userQuestion 用户问题，按原样填入 {userQuestion}。
     * @return 替换三个占位符后的提示词；空参数填入空串，保留参数中的换行、
     *         引号和花括号，不递归替换参数内部的占位符，不修改入参。
     * @throws std::length_error 结果超过字符串容量上限。
     * @throws std::bad_alloc 构建提示词时内存分配失败。
     */
    std::string buildPrompt(const std::string& filename, const std::string& excelData,
                            const std::string& userQuestion) const;

private:
    struct ServerRun;
    struct UploadState;
    struct ModelState;

    /** @brief 校验消息请求、解析已上传工作簿并注册 ChatSDK 的 SSE 分块响应。
     * @param request application/json 请求，fileId/message 必须为非空字符串。
     * @param response 参数错误 400、未知文件 404、媒体类型错误 415、解析失败 422、
     *        模型未配置 503、内部错误 500；成功为 200 text/event-stream。
     * @param stopping 本轮停服标记，用于中断后续流式写入。
     * @throws std::exception 极端情况下响应内存分配失败；常规错误转换为 JSON，
     *         已开始的流以 SSE error 事件报告错误，结束时发送 [DONE]。
     * 每个请求使用独立 SDK 会话，响应结束后回收，流回调独立持有共享状态。
     */
    void sendMessage(const httplib::Request& request, httplib::Response& response,
                     const std::shared_ptr<std::atomic<bool>>& stopping) const;

    /** @brief 接收原始 Excel 二进制，保存文件并登记时间戳 ID 到路径的映射。
     * @param uploads 共享上传状态，独立于服务器外层对象和启停锁。
     * @param request 包含唯一 fileName 查询参数及 application/octet-stream 请求体。
     * @param response 成功返回 200 及 success/result/fileId；参数错误 400、
     *        媒体类型错误 415、保存或内部错误 500，错误体含 success=false。
     * @throws std::exception 极端情况下响应内存分配失败；常规上传错误转换为 JSON。
     * 仅接受 .xlsx 文件名，不在本接口解析工作簿内容。
     */
    static void handleUploadFile(const std::shared_ptr<UploadState>& uploads,
                                 const httplib::Request& request,
                                 httplib::Response& response);

    /** @brief 挂载 build/www 静态页面并集中注册 HTTP 路由，每轮启动调用一次。
     * @param server 即将启动的 httplib 服务器。
     * @param stopping 当前这一轮运行是否已开始停服的共享原子标记。
     * @throws std::runtime_error 静态资源目录不存在或挂载失败。
     * @throws std::exception 路由注册或内存分配失败。
     */
    void bindRoutes(httplib::Server& server,
                    const std::shared_ptr<std::atomic<bool>>& stopping);

    std::string address;
    int port;
    std::shared_ptr<UploadState> uploadState;
    std::shared_ptr<ModelState> modelState;
    std::shared_ptr<std::atomic<bool>> healthState =
        std::make_shared<std::atomic<bool>>(true);
    mutable std::mutex lifecycleMutex;
    std::shared_ptr<ServerRun> currentRun;
};
