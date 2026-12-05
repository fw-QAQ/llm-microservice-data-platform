#pragma once

#include <memory>
#include <string>

namespace biterpc {
class SvcChannels;
}

namespace bitesvc {
class SvcWatcher;
}

namespace httplib {
class Server;
struct Request;
struct Response;
}

namespace GatewayService {

class GatewayServer;

/**
 * @brief 定义网关 HTTP 接口，并在服务器监听前集中完成路由绑定。
 * @details 实现健康检查及九个用户 HTTP 接口；其他子服务仍返回 HTTP 501 文本占位响应。
 *          用户接口仅校验 HTTP 字段结构，格式与长度由用户业务层校验；RPC 超时为 5000 毫秒且不重试。
 *          JSON 解析错误返回 HTTP 400、节点或通信故障返回 503、无效后端响应返回 500。
 *          HTTP 状态与 errorCode 独立设置，用户 RPC 业务失败使用 HTTP 200 并原样返回其错误码与描述。
 *          鉴权无效使用 HTTP 401 和 USER_SESSION_INVALID，不向客户端暴露密码或验证码正文。
 *          最小错误响应也无法序列化时抛出 std::runtime_error，由 httplib 返回 HTTP 500。
 */
class GatewayServiceImpl {
public:
    /**
     * @brief 保存信道管理器和服务发现对象，并确定网关静态资源的绝对目录。
     * @param serviceChannels 非空信道管理器，供后续接口获取后端 RPC Channel。
     * @param serviceWatcher 非空服务发现对象，供构建器启动监控并维护信道管理器中的节点。
     * @param userServiceName 用户服务在信道管理器中的名称，构建器传入服务发现配置中的用户服务名。
     * @note 主函数须在构建组件前完成日志初始化。
     * @throws std::invalid_argument 组件为空，或用户服务名称为空、包含路径分隔符。
     * @details 静态目录使用可执行文件所在目录下的 www，无法解析完整路径时回退到 /www。
     *          此处只持有服务发现对象，不连接 Etcd，也不启动监控线程。
     */
    GatewayServiceImpl(std::shared_ptr<biterpc::SvcChannels> serviceChannels,
                       std::shared_ptr<bitesvc::SvcWatcher> serviceWatcher,
                       const std::string& userServiceName = "userService");

    // 路由回调保存 this 指针，禁止复制或移动接口对象，避免回调指向旧地址。
    GatewayServiceImpl(const GatewayServiceImpl&) = delete;
    GatewayServiceImpl& operator=(const GatewayServiceImpl&) = delete;

    /**
     * @brief 将 API.md 中的 30 条路由绑定到尚未开始监听的 HTTP 服务器。
     * @param server 待配置的服务器；调用方须在启动前串行调用一次。
     * @throws std::logic_error 服务器已经运行，不能再修改路由集合。
     * @details 挂载静态资源目录后注册 API；静态目录缺失时记录警告，仍注册全部 API。
     *          路由通过 this 调用当前对象；调用方须保证监听和请求处理结束后才销毁接口对象。
     *          GatewayServer 使用 unique_ptr 持有本对象，并在释放前停止、回收全部 HTTP 线程。
     */
    void bindRoutes(httplib::Server& server);

private:
    friend class GatewayServer;

    /**
     * @brief 停服后替换本轮服务发现组件，保持已绑定路由引用的接口对象地址不变。
     * @param serviceChannels 新一轮的非空信道管理器。
     * @param serviceWatcher 新一轮的非空监控对象。
     * @details 仅由 GatewayServer 在旧请求全部结束且 HTTP 尚未重启时调用。
     * @throws std::invalid_argument 组件为空。
     */
    void setServiceDiscovery(std::shared_ptr<biterpc::SvcChannels> serviceChannels,
                             std::shared_ptr<bitesvc::SvcWatcher> serviceWatcher);

    /**
     * @brief 健康检查：GET /health。
     * @param request 无业务请求参数。
     * @param response HTTP 200，返回健康状态 JSON。
     * @details JSON：status、service、Unix 秒级 timestamp。
     */
    void health(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 检测用户昵称是否唯一：POST /api/user/valid/nickname。
     * @param request JSON：requestId、nickname。
     * @param response JSON 公共字段及约定结果；错误语义见类注释。
     * @details JSON：requestId、errorCode、errorMsg。
     */
    void handleValidNickname(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 检测用户邮箱是否唯一：POST /api/user/valid/email。
     * @param request JSON：requestId、email。
     * @param response JSON 公共字段及约定结果；错误语义见类注释。
     * @details JSON：requestId、errorCode、errorMsg。
     */
    void handleValidEmail(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 用户注册：POST /api/user/register。
     * @param request JSON：requestId、nickname、password、email。
     * @param response JSON 公共字段及约定结果；错误语义见类注释。
     * @details JSON：requestId、errorCode、errorMsg。
     */
    void handleUserRegister(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 昵称或邮箱与密码登录：POST /api/user/passwd/login。
     * @param request JSON：requestId、username、password。
     * @param response JSON 公共字段及约定结果；错误语义见类注释。
     * @details JSON：公共响应字段及 result.sessionId。
     */
    void handlePasswordLogin(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 获取邮箱验证码：POST /api/user/code。
     * @param request JSON：requestId、email。
     * @param response JSON 公共字段及约定结果；错误语义见类注释。
     * @details JSON：公共响应字段及 result.codeId。
     */
    void handleGetVerifyCode(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 邮箱验证码登录：POST /api/user/vcode/login。
     * @param request JSON：requestId、email、verifyCode、codeId。
     * @param response JSON 公共字段及约定结果；错误语义见类注释。
     * @details JSON：公共响应字段及 result.sessionId。
     */
    void handleVerifyCodeLogin(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 用户会话登录：POST /api/user/session/login。
     * @param request JSON：requestId、sessionId。
     * @param response JSON 公共字段及约定结果；错误语义见类注释。
     * @details JSON：requestId、errorCode、errorMsg。
     */
    void handleSessionLogin(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 退出登录：POST /api/user/logout。
     * @param request JSON：requestId、sessionId。
     * @param response JSON 公共字段及约定结果；错误语义见类注释。
     * @details 先调用 IsSessionValid 鉴权，成功后才调用 Logout；鉴权失败立即返回。
     */
    void handleLogout(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 获取用户信息：POST /api/user/info。
     * @param request 查询参数：requestId、sessionId、userId；按文档使用 POST。
     * @param response JSON 公共字段及约定结果；错误语义见类注释。
     * @details JSON：公共响应字段及 result.userInfo{userId,nickname,email}。
     *          先调用 IsSessionValid 鉴权，将查询中的 userId 传给用户服务，由业务层检查资料访问权限。
     */
    void handleGetUserInfo(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 上传文件元信息：POST /api/file/upload/info。
     * @param request JSON：requestId、sessionId、fileInfo{filename,fileSize,fileExt}、可选 chatSessionId。
     * @param response 当前阶段为 HTTP 501 文本占位响应。
     * @details JSON：公共响应字段及 result.fileId。
     */
    void uploadFileInfo(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 获取文件信息：GET /api/file/info。
     * @param request 查询参数：requestId、sessionId、fileId。
     * @param response 当前阶段为 HTTP 501 文本占位响应。
     * @details JSON：公共响应字段及 result{fileId,fileName,fileSize,uploadTime,fileExt}。
     */
    void getFileInfo(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 上传 Excel 文件二进制数据：POST /api/file/upload。
     * @param request 查询参数：requestId、sessionId、fileId；请求体为 application/octet-stream。
     * @param response 当前阶段为 HTTP 501 文本占位响应。
     * @details JSON：公共响应字段及 result.fileId。
     */
    void uploadFile(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 下载文件：GET /api/file/download。
     * @param request 查询参数：requestId、sessionId、fileId。
     * @param response 当前阶段为 HTTP 501 文本占位响应。
     * @details 后续成功响应为二进制流，设置 application/octet-stream 和附件文件名。
     */
    void downloadFile(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 删除指定文件：DELETE /api/file/{fileId}。
     * @param request 路径参数：fileId；查询参数：requestId、sessionId。
     * @param response 当前阶段为 HTTP 501 文本占位响应。
     * @details JSON：requestId、errorCode、errorMsg；成功描述按文档为“删除成功”。
     */
    void deleteFile(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 分页预览 Excel 文件：POST /api/file/preview。
     * @param request JSON：requestId、sessionId、fileId；可选 pageNumber 默认 1、pageSize 默认 50。
     * @param response 当前阶段为 HTTP 501 文本占位响应。
     * @details JSON：公共响应字段及 result 内文件信息、excelData.sheets 的结构与分页数据。
     */
    void previewExcel(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 获取用户文件列表：POST /api/file/list。
     * @param request JSON：requestId、sessionId。
     * @param response 当前阶段为 HTTP 501 文本占位响应。
     * @details JSON：公共响应字段及 result.fileList。
     */
    void getFileList(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 关联文件与聊天会话：POST /api/file/chat/map。
     * @param request JSON：requestId、sessionId、fileId、chatSessionId。
     * @param response 当前阶段为 HTTP 501 文本占位响应。
     * @details JSON：requestId、errorCode、errorMsg。
     */
    void mapFileToChat(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 上传 SQLite 文件二进制数据：POST /api/file/sqlite/upload。
     * @param request 查询参数：requestId、sessionId、filename；请求体为 application/octet-stream。
     * @param response 当前阶段为 HTTP 501 文本占位响应。
     * @details JSON：公共响应字段及 result.fileId。
     */
    void uploadSqlite(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 建立数据库连接：POST /api/db/connect。
     * @param request JSON：requestId、sessionId、database；MySQL 配置含 host/port/name/username/password/charset。
     * @param response 当前阶段为 HTTP 501 文本占位响应。
     * @details JSON：公共响应字段及 result.connectionId；SQLite 配置使用 fileId 和可选 readonly。
     */
    void connectDatabase(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 关闭数据库连接：POST /api/db/disconnect。
     * @param request JSON：requestId、sessionId、connectionId；保持文档中的字段名称。
     * @param response 当前阶段为 HTTP 501 文本占位响应。
     * @details JSON：requestId、errorCode、errorMsg。
     */
    void disconnectDatabase(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 获取数据库表列表：GET /api/db/tables。
     * @param request 查询参数：requestId、sessionId、dbConnectId。
     * @param response 当前阶段为 HTTP 501 文本占位响应。
     * @details JSON：公共响应字段及 result.tables。
     */
    void getDatabaseTables(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 获取指定数据库表数据：POST /api/db/table/data。
     * @param request JSON：requestId、sessionId、dbConnectId、tableName；可选 forceOriginal 默认 false。
     * @param response 当前阶段为 HTTP 501 文本占位响应。
     * @details JSON：公共响应字段及 result.tableSchema 内的 columnInfo、tableData.rows。
     */
    void getTableData(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 获取连接对应的临时表信息：POST /api/db/connection/status。
     * @param request JSON：requestId、sessionId、dbConnectId。
     * @param response 当前阶段为 HTTP 501 文本占位响应。
     * @details JSON：公共响应字段及 result{tempTables,hasModifications}。
     */
    void getConnectionStatus(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 获取支持的模型列表：POST /api/ai/models。
     * @param request JSON：requestId、sessionId；按文档使用 POST。
     * @param response 当前阶段为 HTTP 501 文本占位响应。
     * @details JSON：公共响应字段及 result.modelList。
     */
    void getModelList(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 新建模型聊天会话：POST /api/ai/session/create。
     * @param request JSON：requestId、sessionId、modelName、title；首次创建时 title 可不填写。
     * @param response 当前阶段为 HTTP 501 文本占位响应。
     * @details JSON：公共响应字段及 result{chatSessionId,modelName}。
     */
    void createChatSession(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 获取聊天会话列表：POST /api/ai/chatSessionLists。
     * @param request JSON：requestId、sessionId；路由保留 chatSessionLists 的大小写。
     * @param response 当前阶段为 HTTP 501 文本占位响应。
     * @details JSON：公共响应字段及 result.chatSessionLists。
     */
    void getChatSessionList(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 获取聊天会话历史消息：POST /api/ai/history。
     * @param request JSON：requestId、sessionId、chatSessionId。
     * @param response 当前阶段为 HTTP 501 文本占位响应。
     * @details JSON：公共响应字段及 result{messageList,fileId,sessionType,dbConnectionInfo}。
     */
    void getHistory(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 删除聊天会话：POST /api/ai/delete。
     * @param request JSON：requestId、sessionId、chatSessionId。
     * @param response 当前阶段为 HTTP 501 文本占位响应。
     * @details JSON：requestId、errorCode、errorMsg。
     */
    void deleteChatSession(const httplib::Request& request, httplib::Response& response) const;

    /**
     * @brief 向模型发送流式消息：POST /api/ai/sendStreamMessage。
     * @param request JSON：requestId、sessionId、chatSessionId、chatType、message；可选 fileId/dbConnectId/dbType/tableName。
     * @param response 当前阶段为 HTTP 501 文本占位响应。
     * @details 后续使用 SSE：data 消息含 content/done/errorCode/errorMsg，以 data: [DONE] 结束。
     */
    void sendStreamMessage(const httplib::Request& request, httplib::Response& response) const;

    std::shared_ptr<biterpc::SvcChannels> _serviceChannels;  // 保存后端服务节点，供接口通过 getNode() 获取 RPC 信道。
    std::shared_ptr<bitesvc::SvcWatcher> _serviceWatcher;  // 持有服务发现对象，使其生命周期覆盖接口回调的使用期间。
    std::string _userServiceName;  // 用户 RPC 服务名称，与 main 的 user_service 配置保持一致。
    std::string _exePath;  // 静态资源绝对目录：可执行文件同级的 www；路径解析失败时使用 /www。
};

}  // namespace GatewayService
