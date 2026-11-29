#pragma once

#include <exception>
#include <string>

namespace chat2Data {

enum class ErrorCode : int {
    SUCCESS = 0,

    // 用户子服务：100~199，命名格式 USER_xxx_xxx。
    // 文件子服务：200~299，命名格式 FILE_xxx_xxx。
    // 数据库子服务：300~399，命名格式 DB_xxx_xxx。
    // Excel 解析子服务：400~499，命名格式 EXCEL_xxx_xxx。
    // 通知子服务：500~599，命名格式 NOTIFY_xxx_xxx。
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
