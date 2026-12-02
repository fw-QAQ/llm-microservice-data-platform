#include <array>
#include <unordered_map>

#include "errorHandler.h"

namespace chat2Data {

std::string error2String(ErrorCode errorCode) {
    static const std::unordered_map<ErrorCode, std::string> ERROR_DESCRIPTIONS = {
        {ErrorCode::SUCCESS, "操作成功"},

        // 用户子服务错误描述：100~199。
        {ErrorCode::USER_INVALID_ARGUMENT, "用户数据访问参数无效"},
        {ErrorCode::USER_MYSQL_ERROR, "MySQL操作失败"},
        {ErrorCode::USER_DUPLICATE_DATA, "用户或会话唯一字段冲突"},
        {ErrorCode::USER_REDIS_ERROR, "Redis操作失败"},
        {ErrorCode::USER_CACHE_FORMAT_ERROR, "缓存数据格式无效"},
        {ErrorCode::USER_JSON_ERROR, "JSON序列化失败"},
        {ErrorCode::USER_CACHE_INVALIDATION_ERROR, "数据库已提交但缓存失效失败"},
        {ErrorCode::USER_VERIFY_CODE_EXISTS, "验证码记录已存在"},
        // 文件子服务错误描述：200~299。
        // 数据库子服务错误描述：300~399。
        // Excel 解析子服务错误描述：400~499。
        // 通知子服务错误描述：500~599。
        // AI 子服务错误描述：600~699。
        // 网关子服务错误描述：700~799。
    };

    const auto description = ERROR_DESCRIPTIONS.find(errorCode);
    if (description == ERROR_DESCRIPTIONS.end()) {
        return "未知错误";
    }
    return description->second;
}

std::string getServiceName(ErrorCode errorCode) {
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
}

ErrorCode Chat2DataException::getErrorCode() const noexcept {
    return _errorCode;
}

const char* Chat2DataException::what() const noexcept {
    // 缓存完整消息，避免返回临时字符串的指针或在 noexcept 方法中分配内存。
    return _message.c_str();
}

}  // namespace chat2Data
