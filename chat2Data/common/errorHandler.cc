#include <array>
#include <unordered_map>

#include "errorHandler.h"

namespace chat2Data {

std::string error2String(ErrorCode errorCode) {
    //1.复用进程内只读错误描述表，不在每次构造业务异常时重新创建映射
    static const std::unordered_map<ErrorCode, std::string> ERROR_DESCRIPTIONS = {
        {ErrorCode::SUCCESS, "操作成功"},

        // 用户子服务错误描述：100~199。
        {ErrorCode::USER_INVALID_ARGUMENT, "用户服务参数无效"},
        {ErrorCode::USER_MYSQL_ERROR, "MySQL操作失败"},
        {ErrorCode::USER_DUPLICATE_DATA, "用户或会话唯一字段冲突"},
        {ErrorCode::USER_REDIS_ERROR, "Redis操作失败"},
        {ErrorCode::USER_CACHE_FORMAT_ERROR, "缓存数据格式无效"},
        {ErrorCode::USER_JSON_ERROR, "JSON序列化失败"},
        {ErrorCode::USER_CACHE_INVALIDATION_ERROR, "数据库已提交但是缓存删除失败"},
        {ErrorCode::USER_VERIFY_CODE_EXISTS, "验证码记录已存在"},
        {ErrorCode::USER_NICKNAME_EXISTS, "用户昵称已存在"},
        {ErrorCode::USER_EMAIL_EXISTS, "用户邮箱已存在"},
        {ErrorCode::USER_NOT_FOUND, "用户不存在"},
        {ErrorCode::USER_PASSWORD_MISMATCH, "用户名或密码错误"},
        {ErrorCode::USER_PASSWORD_HASH_ERROR, "bcrypt密码处理失败或存储格式无效"},
        {ErrorCode::USER_SESSION_INVALID, "登录会话不存在或已失效"},
        {ErrorCode::USER_ACCESS_DENIED, "禁止访问其他用户的个人信息"},
        {ErrorCode::USER_VERIFY_CODE_INVALID, "验证码无效、已过期、已使用或不匹配"},
        {ErrorCode::USER_BUSINESS_ERROR, "用户业务处理失败"},
        // 文件子服务错误描述：200~299。
        {ErrorCode::FILE_INVALID_ARGUMENT, "文件服务参数无效"},
        {ErrorCode::FILE_MYSQL_ERROR, "文件数据库操作失败"},
        {ErrorCode::FILE_DUPLICATE_DATA, "文件数据重复"},
        {ErrorCode::FILE_REDIS_ERROR, "文件缓存操作失败"},
        {ErrorCode::FILE_CACHE_FORMAT_ERROR, "文件缓存JSON解析失败"},
        {ErrorCode::FILE_JSON_ERROR, "文件缓存JSON序列化失败"},
        {ErrorCode::FILE_CACHE_INVALIDATION_ERROR, "文件数据库已提交但缓存删除失败"},
        {ErrorCode::FILE_NOT_FOUND, "文件不存在"},
        {ErrorCode::FILE_ACCESS_DENIED, "无权访问该文件"},
        {ErrorCode::FILE_CONTENT_NOT_UPLOADED, "文件内容尚未上传"},
        {ErrorCode::FILE_ALREADY_UPLOADED, "文件内容已经上传"},
        {ErrorCode::FILE_FDFS_ERROR, "FastDFS操作失败"},
        {ErrorCode::FILE_RPC_ERROR, "文件依赖服务RPC失败"},
        {ErrorCode::FILE_DEPENDENCY_NOT_READY, "依赖的存储或AI服务尚未就绪"},
        {ErrorCode::FILE_CONCURRENT_MODIFICATION, "文件正在被其他请求修改"},
        {ErrorCode::FILE_RPC_START_ERROR, "文件RPC启动失败"},
        {ErrorCode::FILE_REGISTER_ERROR, "文件服务注册或发现失败"},
        {ErrorCode::FILE_SERVER_NOT_RUNNING, "文件服务器未运行"},
        {ErrorCode::FILE_BUSINESS_ERROR, "文件业务处理失败"},
        {ErrorCode::FILE_SESSION_INVALID, "文件访问会话无效"},
        // 数据库子服务错误描述：300~399。
        {ErrorCode::DB_INVALID_ARGUMENT, "数据库配置或参数无效"},
        {ErrorCode::DB_INVALID_SQL, "SQL不符合支持范围或单语句规则"},
        {ErrorCode::DB_DANGEROUS_SQL, "SQL包含禁止操作"},
        {ErrorCode::DB_NOT_CONNECTED, "数据库未连接或连接已失效"},
        {ErrorCode::DB_CONNECTION_ERROR, "数据库连接失败"},
        {ErrorCode::DB_QUERY_ERROR, "SQL执行或结果读取失败"},
        {ErrorCode::DB_PREPARE_ERROR, "SQL预编译失败"},
        {ErrorCode::DB_BIND_ERROR, "SQL参数或结果绑定失败"},
        {ErrorCode::DB_TRANSACTION_ERROR, "数据库事务操作失败"},
        {ErrorCode::DB_UNSUPPORTED_DATABASE, "数据库类型未注册"},
        {ErrorCode::DB_FACTORY_ERROR, "数据库驱动注册或创建失败"},
        {ErrorCode::DB_JSON_ERROR, "数据库结果JSON序列化失败"},
        {ErrorCode::DB_UNSUPPORTED_VALUE, "数据库返回值类型不受支持"},
        {ErrorCode::DB_CONNECTION_NOT_FOUND, "数据库连接不存在"},
        {ErrorCode::DB_ACCESS_DENIED, "无权访问数据库连接或数据表"},
        {ErrorCode::DB_READ_ONLY, "只读连接不允许修改"},
        {ErrorCode::DB_RPC_ERROR, "数据库依赖服务调用失败"},
        {ErrorCode::DB_LOCAL_FILE_ERROR, "SQLite本地文件操作失败"},
        {ErrorCode::DB_COPY_ERROR, "创建数据表副本失败"},
        {ErrorCode::DB_RPC_START_ERROR, "数据库RPC启动失败"},
        {ErrorCode::DB_REGISTER_ERROR, "数据库服务注册或发现失败"},
        {ErrorCode::DB_BUSINESS_ERROR, "数据库业务处理失败"},
        {ErrorCode::DB_SESSION_INVALID, "数据库操作会话无效"},
        {ErrorCode::DB_SERVER_NOT_RUNNING, "数据库服务未运行"},
        {ErrorCode::DB_CLEANUP_ERROR, "数据库资源清理未完成"},
        // Excel 解析子服务错误描述：400~499。
        {ErrorCode::EXCEL_INVALID_ARGUMENT, "Excel解析服务参数无效"},
        {ErrorCode::EXCEL_FILE_OPEN_ERROR, "Excel文件打开失败"},
        {ErrorCode::EXCEL_WORKSHEET_NOT_FOUND, "Excel工作表不存在"},
        {ErrorCode::EXCEL_PARSE_ERROR, "Excel工作表解析失败"},
        {ErrorCode::EXCEL_RPC_START_ERROR, "Excel解析RPC启动失败"},
        {ErrorCode::EXCEL_REGISTER_ERROR, "Excel解析服务注册失败"},
        {ErrorCode::EXCEL_BUSINESS_ERROR, "Excel解析业务处理失败"},
        {ErrorCode::EXCEL_SERVER_NOT_RUNNING, "Excel解析服务器未运行"},
        {ErrorCode::EXCEL_TEMP_FILE_ERROR, "Excel临时文件操作失败"},
        // 通知子服务错误描述：500~599。
        {ErrorCode::NOTIFY_INVALID_ARGUMENT, "通知服务参数无效"},
        {ErrorCode::NOTIFY_CURL_INIT_ERROR, "邮件全局环境初始化失败"},
        {ErrorCode::NOTIFY_SEND_ERROR, "邮件投递失败"},
        {ErrorCode::NOTIFY_WORKER_STOPPED, "邮件工作线程未启动或已停止"},
        {ErrorCode::NOTIFY_QUEUE_FULL, "邮件任务队列已满"},
        {ErrorCode::NOTIFY_BUSINESS_ERROR, "通知业务处理失败"},
        // AI 子服务错误描述：600~699。
        {ErrorCode::AI_INVALID_ARGUMENT, "参数无效"},
        {ErrorCode::AI_MYSQL_ERROR, "会话数据库操作失败"},
        {ErrorCode::AI_REDIS_ERROR, "会话缓存操作失败"},
        {ErrorCode::AI_JSON_ERROR, "连接信息或会话缓存格式错误"},
        {ErrorCode::AI_SESSION_NOT_FOUND, "聊天会话不存在"},
        {ErrorCode::AI_ACCESS_DENIED, "无权操作该聊天会话或文件"},
        {ErrorCode::AI_MODEL_NOT_AVAILABLE, "模型不可用"},
        {ErrorCode::AI_SDK_INIT_ERROR, "模型服务初始化失败"},
        {ErrorCode::AI_SESSION_CREATE_ERROR, "创建模型会话失败"},
        {ErrorCode::AI_SESSION_DELETE_ERROR, "删除模型会话失败"},
        {ErrorCode::AI_SESSION_READ_ERROR, "读取模型会话失败"},
        {ErrorCode::AI_FILE_MISMATCH, "文件与聊天会话不匹配"},
        {ErrorCode::AI_RPC_START_ERROR, "AI服务监听失败"},
        {ErrorCode::AI_REGISTER_ERROR, "AI服务注册或发现失败"},
        {ErrorCode::AI_SERVER_NOT_RUNNING, "AI服务器未运行"},
        {ErrorCode::AI_NOT_IMPLEMENTED, "暂不支持发送消息"},
        {ErrorCode::AI_BUSINESS_ERROR, "AI业务处理失败"},
        {ErrorCode::AI_STREAM_ERROR, "流式连接建立或写入失败"},
        {ErrorCode::AI_MODEL_RESPONSE_ERROR, "模型未返回完整回复"},
        {ErrorCode::AI_TABLE_NOT_FOUND, "没有可用于分析的数据表"},
        {ErrorCode::AI_SQL_EXTRACT_ERROR, "模型未返回唯一完整的 SQL 语句"},
        {ErrorCode::AI_SUMMARY_ERROR, "模型返回的总结格式错误"},
        {ErrorCode::AI_EMAIL_HISTORY_ERROR, "当前会话没有完整的分析结果"},
        {ErrorCode::AI_EMAIL_GENERATE_ERROR, "邮件主题或正文生成失败"},
        {ErrorCode::AI_MESSAGE_SAVE_ERROR, "聊天消息保存失败"},
        {ErrorCode::AI_SESSION_BUSY, "当前会话正在处理消息，请稍后再试"},
        {ErrorCode::AI_DEPENDENCY_ERROR, "调用依赖服务失败"},
        // 网关子服务错误描述：700~799。
    };

    //2.未知数值保留为“未知错误”，不会因为处于某个服务区间就被误判为成功
    const auto description = ERROR_DESCRIPTIONS.find(errorCode);
    if (description == ERROR_DESCRIPTIONS.end()) {
        return "未知错误";
    }
    return description->second;
}

std::string getServiceName(ErrorCode errorCode) {
    //1.先处理成功码，剩余数值再按约定的服务区间归属
    if (errorCode == ErrorCode::SUCCESS) {
        return "操作成功";
    }

    struct ServiceErrorRange {
        int firstCode;  // 服务错误码区间的下界，包含该值。
        int lastCode;  // 服务错误码区间的上界，包含该值。
        const char* serviceName;  // 区间对应的服务名称，指向字符串字面量。
    };

    // 服务归属按保留区间判断，与具体错误码是否已加入描述映射无关。
    static constexpr std::array<ServiceErrorRange, 7> SERVICE_ERROR_RANGES = {{
        {100, 199, "userService"},
        {200, 299, "fileService"},
        {300, 399, "dbService"},
        {400, 499, "excelService"},
        {500, 599, "notifyService"},
        {600, 699, "aiService"},
        {700, 799, "gatewayService"},
    }};

    //2.区间判断与具体描述表分离，新加服务内错误码时无需逐个修改服务归属
    const auto value = static_cast<int>(errorCode);
    for (const auto& range : SERVICE_ERROR_RANGES) {
        if (value >= range.firstCode && value <= range.lastCode) {
            return range.serviceName;
        }
    }
    return "未知服务";
}

Chat2DataException::Chat2DataException(ErrorCode errorCode)
    : _errorCode(errorCode),
      _message("[" + getServiceName(_errorCode) + "]: " + error2String(_errorCode)) {
    // 完整消息在构造时一次生成，what() 中只返回已有字符串，满足 noexcept 约定。
}

ErrorCode Chat2DataException::getErrorCode() const noexcept {
    return _errorCode;
}

const char* Chat2DataException::what() const noexcept {
    // 缓存完整消息，避免返回临时字符串的指针或在 noexcept 方法中分配内存。
    return _message.c_str();
}

}  // namespace chat2Data
