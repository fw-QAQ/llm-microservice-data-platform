#pragma once

#include <exception>
#include <string>

namespace chat2Data {

enum class ErrorCode : int {
    SUCCESS = 0,

    // 用户子服务：100~199，命名格式 USER_xxx_xxx。
    USER_INVALID_ARGUMENT = 100,  // 用户服务参数无效。
    USER_MYSQL_ERROR = 101,  // MySQL操作失败。
    USER_DUPLICATE_DATA = 102,  // 用户或会话唯一字段冲突。
    USER_REDIS_ERROR = 103,  // Redis操作失败。
    USER_CACHE_FORMAT_ERROR = 104,  // 缓存数据格式无效。
    USER_JSON_ERROR = 105,  // JSON序列化失败。
    USER_CACHE_INVALIDATION_ERROR = 106,  // 数据库已提交但是缓存删除失败。
    USER_VERIFY_CODE_EXISTS = 107,  // 验证码记录已存在。
    USER_NICKNAME_EXISTS = 108,  // 用户昵称已存在。
    USER_EMAIL_EXISTS = 109,  // 用户邮箱已存在。
    USER_NOT_FOUND = 110,  // 用户不存在。
    USER_PASSWORD_MISMATCH = 111,  // 用户名或密码错误。
    USER_PASSWORD_HASH_ERROR = 112,  // bcrypt 密码处理失败或存储格式无效。
    USER_SESSION_INVALID = 113,  // 登录会话不存在或已失效。
    USER_ACCESS_DENIED = 114,  // 禁止访问其他用户的个人信息。
    USER_VERIFY_CODE_INVALID = 115,  // 验证码不存在、过期、已使用或与邮箱/正文不匹配。
    USER_BUSINESS_ERROR = 116,  // 用户业务发生未分类异常或返回无效结果。
    // 文件子服务：200~299，命名格式 FILE_xxx_xxx。
    FILE_INVALID_ARGUMENT = 200,  // 参数、文件名、后缀或依赖无效。
    FILE_MYSQL_ERROR = 201,  // 文件或映射数据库操作失败。
    FILE_DUPLICATE_DATA = 202,  // 文件 ID 或 worksheet 映射唯一约束冲突。
    FILE_REDIS_ERROR = 203,  // 文件缓存命令失败。
    FILE_CACHE_FORMAT_ERROR = 204,  // 缓存字段不是有效 JSON。
    FILE_JSON_ERROR = 205,  // 缓存 JSON 序列化失败。
    FILE_CACHE_INVALIDATION_ERROR = 206,  // 数据库已提交，但缓存失效失败。
    FILE_NOT_FOUND = 207,  // 指定文件不存在。
    FILE_ACCESS_DENIED = 208,  // 禁止操作其他用户的文件。
    FILE_CONTENT_NOT_UPLOADED = 209,  // 文件仅有元数据，尚无 FastDFS 内容。
    FILE_ALREADY_UPLOADED = 210,  // 文件内容已上传，不允许隐式覆盖。
    FILE_FDFS_ERROR = 211,  // FastDFS 上传、下载、删除或初始化失败。
    FILE_RPC_ERROR = 212,  // 依赖服务无节点、通信失败或返回无效数据。
    FILE_DEPENDENCY_NOT_READY = 213,  // 存储或 AI 服务暂未实现。
    FILE_CONCURRENT_MODIFICATION = 214,  // 文件内容已被其他操作修改。
    FILE_RPC_START_ERROR = 215,  // 文件 RPC 绑定或监听失败。
    FILE_REGISTER_ERROR = 216,  // 服务注册或服务发现初始化失败。
    FILE_SERVER_NOT_RUNNING = 217,  // 服务器尚未启动或已经停止。
    FILE_BUSINESS_ERROR = 218,  // 未分类的文件业务异常。
    FILE_SESSION_INVALID = 219,  // 内部调用使用的登录会话失效。
    // 数据库子服务：300~399，命名格式 DB_xxx_xxx。
    DB_INVALID_ARGUMENT = 300,  // 配置、标识符或参数无效。
    DB_INVALID_SQL = 301,  // SQL 词法、类型或单语句规则无效。
    DB_DANGEROUS_SQL = 302,  // SQL 命中禁止的数据库或危险操作。
    DB_NOT_CONNECTED = 303,  // 数据库尚未连接或连接已经失效。
    DB_CONNECTION_ERROR = 304,  // 客户端初始化或建立连接失败。
    DB_QUERY_ERROR = 305,  // SQL 执行或结果读取失败。
    DB_PREPARE_ERROR = 306,  // SQL 预编译失败。
    DB_BIND_ERROR = 307,  // 参数数量或参数/结果绑定失败。
    DB_TRANSACTION_ERROR = 308,  // 事务状态、提交或回滚失败。
    DB_UNSUPPORTED_DATABASE = 309,  // 工厂未注册此数据库类型。
    DB_FACTORY_ERROR = 310,  // 注册重复、配置类型不匹配或创建结果无效。
    DB_JSON_ERROR = 311,  // 结果结构或 JSON 序列化失败。
    DB_UNSUPPORTED_VALUE = 312,  // 当前五种标量类型无法表达数据库返回值。
    DB_CONNECTION_NOT_FOUND = 313,  // 数据库连接不存在。
    DB_ACCESS_DENIED = 314,  // 无权访问数据库连接或数据表。
    DB_READ_ONLY = 315,  // 只读连接不允许修改。
    DB_RPC_ERROR = 316,  // 数据库依赖服务调用失败。
    DB_LOCAL_FILE_ERROR = 317,  // SQLite本地文件操作失败。
    DB_COPY_ERROR = 318,  // 创建数据表副本失败。
    DB_RPC_START_ERROR = 319,  // 数据库RPC启动失败。
    DB_REGISTER_ERROR = 320,  // 数据库服务注册或发现失败。
    DB_BUSINESS_ERROR = 321,  // 数据库业务处理失败。
    DB_SESSION_INVALID = 322,  // 数据库操作会话无效。
    DB_SERVER_NOT_RUNNING = 323,  // 数据库服务未运行。
    DB_CLEANUP_ERROR = 324,  // 数据库资源清理未完成。
    // Excel 解析子服务：400~499，命名格式 EXCEL_xxx_xxx。
    EXCEL_INVALID_ARGUMENT = 400,  // 文件路径、工作表名称、依赖或监听端口无效。
    EXCEL_FILE_OPEN_ERROR = 401,  // 本地文件不存在、不可读或不是有效工作簿。
    EXCEL_WORKSHEET_NOT_FOUND = 402,  // 请求的 worksheet 不存在。
    EXCEL_PARSE_ERROR = 403,  // 工作表读取、单元格转换或类型分析失败。
    EXCEL_RPC_START_ERROR = 404,  // RPC 接口绑定或监听启动失败。
    EXCEL_REGISTER_ERROR = 405,  // 向注册中心登记失败。
    EXCEL_BUSINESS_ERROR = 406,  // 未分类 Excel 业务异常。
    EXCEL_SERVER_NOT_RUNNING = 407,  // 服务器尚未完成构建或已停止。
    EXCEL_TEMP_FILE_ERROR = 408,  // 本机临时目录创建、文件写入或清理失败。
    // 通知子服务：500~599，命名格式 NOTIFY_xxx_xxx。
    NOTIFY_INVALID_ARGUMENT = 500,  // SMTP 配置、组件依赖或队列容量无效。
    NOTIFY_CURL_INIT_ERROR = 501,  // CURL 全局初始化失败。
    NOTIFY_SEND_ERROR = 502,  // 异步 SMTP 投递失败，仅后台日志报告。
    NOTIFY_WORKER_STOPPED = 503,  // 工作线程未启动或已停止接收。
    NOTIFY_QUEUE_FULL = 504,  // 等待队列已满，任务未接收。
    NOTIFY_BUSINESS_ERROR = 505,  // 未分类通知业务异常。
    // AI 子服务：600~699，命名格式 AI_xxx_xxx。
    AI_INVALID_ARGUMENT = 600,  // 参数无效。
    AI_MYSQL_ERROR = 601,  // 会话数据库操作失败。
    AI_REDIS_ERROR = 602,  // 会话缓存操作失败。
    AI_JSON_ERROR = 603,  // 连接信息或会话缓存格式错误。
    AI_SESSION_NOT_FOUND = 604,  // 聊天会话不存在。
    AI_ACCESS_DENIED = 605,  // 无权操作该聊天会话或文件。
    AI_MODEL_NOT_AVAILABLE = 606,  // 模型不可用。
    AI_SDK_INIT_ERROR = 607,  // 模型服务初始化失败。
    AI_SESSION_CREATE_ERROR = 608,  // 创建模型会话失败。
    AI_SESSION_DELETE_ERROR = 609,  // 删除模型会话失败。
    AI_SESSION_READ_ERROR = 610,  // 读取模型会话失败。
    AI_FILE_MISMATCH = 611,  // 文件与聊天会话不匹配。
    AI_RPC_START_ERROR = 612,  // AI服务监听失败。
    AI_REGISTER_ERROR = 613,  // AI服务注册或发现失败。
    AI_SERVER_NOT_RUNNING = 614,  // AI服务器未运行。
    AI_NOT_IMPLEMENTED = 615,  // 暂不支持发送消息。
    AI_BUSINESS_ERROR = 616,  // AI业务处理失败。
    AI_STREAM_ERROR = 617,  // 流式连接建立或写入失败。
    AI_MODEL_RESPONSE_ERROR = 618,  // 模型未返回完整回复。
    AI_TABLE_NOT_FOUND = 619,  // 没有可用于分析的数据表。
    AI_SQL_EXTRACT_ERROR = 620,  // 模型未返回唯一完整的 SQL 语句。
    AI_SUMMARY_ERROR = 621,  // 模型返回的总结格式错误。
    AI_EMAIL_HISTORY_ERROR = 622,  // 当前会话没有完整的分析结果。
    AI_EMAIL_GENERATE_ERROR = 623,  // 邮件主题或正文生成失败。
    AI_MESSAGE_SAVE_ERROR = 624,  // 聊天消息保存失败。
    AI_SESSION_BUSY = 625,  // 当前会话正在处理消息，请稍后再试。
    AI_DEPENDENCY_ERROR = 626,  // 调用依赖服务失败。
    // 网关子服务：700~799，命名格式 GATEWAY_xxx_xxx。
};

/**
 * @brief 获取错误码对应的描述。
 * @param errorCode 待查询的错误码。
 * @return 已定义错误的描述；未定义时返回“未知错误”。
 */
std::string error2String(ErrorCode errorCode);

/**
 * @brief 根据错误码的整数区间获取所属子服务名称。
 * @param errorCode 待查询的错误码，允许查询尚未定义的区间内数值。
 * @return SUCCESS 返回“操作成功”；其余返回所属子服务名称或“未知服务”。
 */
std::string getServiceName(ErrorCode errorCode);

class Chat2DataException : public std::exception {
public:
    /**
     * @brief 保存错误码和格式化后的异常消息。
     * @param errorCode 触发异常的错误码。
     */
    explicit Chat2DataException(ErrorCode errorCode);

    /**
     * @brief 获取构造异常时传入的错误码。
     * @return 异常保存的原始错误码。
     */
    ErrorCode getErrorCode() const noexcept;

    /**
     * @brief 获取“[服务名称]: 错误描述符”格式的异常消息。
     * @return 由当前异常对象持有的字符串指针。
     */
    const char* what() const noexcept override;

private:
    ErrorCode _errorCode;  // 保存原始错误码，供 getErrorCode() 直接读取。
    std::string _message;  // 缓存格式化消息，供 what() 返回稳定的字符串指针。
};

}  // namespace chat2Data
