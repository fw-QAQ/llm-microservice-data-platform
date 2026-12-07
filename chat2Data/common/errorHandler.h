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
    // 数据库子服务：300~399，命名格式 DB_xxx_xxx。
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
