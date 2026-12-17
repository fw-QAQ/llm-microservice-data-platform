#include <array>
#include <exception>
#include <limits>
#include <memory>
#include <string>
#include <utility>

#include <gtest/gtest.h>

#include "errorHandler.h"

namespace chat2Data {
namespace {

TEST(ErrorHandlerTest, SuccessHasZeroCodeAndExpectedDescription) {
    EXPECT_EQ(static_cast<int>(ErrorCode::SUCCESS), 0);
    EXPECT_EQ(error2String(ErrorCode::SUCCESS), "操作成功");
    EXPECT_EQ(getServiceName(ErrorCode::SUCCESS), "操作成功");
}

// 新增发送消息的错误码都应具有 AI 服务归属和可展示的错误说明。
TEST(ErrorHandlerTest, MessageErrorsHaveDescriptions) {
    //1.逐一检查当前消息模块的连续错误码。
    for (int value = static_cast<int>(ErrorCode::AI_STREAM_ERROR);
         value <= static_cast<int>(ErrorCode::AI_DEPENDENCY_ERROR); ++value) {
        const ErrorCode code = static_cast<ErrorCode>(value);
        EXPECT_EQ(getServiceName(code), "aiService");
        EXPECT_NE(error2String(code), "未知错误");
    }
}

// 未定义的数值保持未知错误，避免后续扩展错误码时误用。
TEST(ErrorHandlerTest, UndefinedCodesHaveUnknownDescription) {
    // 排除已定义的服务错误码，不能仅凭区间返回成功描述。
    for (int value = 117; value <= 799; ++value) {
        if ((value >= 200 && value <= 219) || (value >= 300 && value <= 324) || (value >= 400 && value <= 408)
            || (value >= 500 && value <= 505)
            || (value >= 600 && value <= static_cast<int>(ErrorCode::AI_DEPENDENCY_ERROR))) {
            continue;
        }
        SCOPED_TRACE(value);
        EXPECT_EQ(error2String(static_cast<ErrorCode>(value)), "未知错误");
    }

    const std::array<int, 6> unknownCodes = {{
        std::numeric_limits<int>::min(), -1, 1, 99, 800, std::numeric_limits<int>::max(),
    }};
    for (const auto value : unknownCodes) {
        SCOPED_TRACE(value);
        EXPECT_EQ(error2String(static_cast<ErrorCode>(value)), "未知错误");
    }
}


// 验证新增数据访问错误码拥有用户服务归属、明确描述及可读异常消息。
TEST(ErrorHandlerTest, UserDataErrorsHaveDescriptions) {
    const std::array<ErrorCode, 17> codes{{
        ErrorCode::USER_INVALID_ARGUMENT, ErrorCode::USER_MYSQL_ERROR,
        ErrorCode::USER_DUPLICATE_DATA, ErrorCode::USER_REDIS_ERROR,
        ErrorCode::USER_CACHE_FORMAT_ERROR, ErrorCode::USER_JSON_ERROR,
        ErrorCode::USER_CACHE_INVALIDATION_ERROR, ErrorCode::USER_VERIFY_CODE_EXISTS,
        ErrorCode::USER_NICKNAME_EXISTS, ErrorCode::USER_EMAIL_EXISTS, ErrorCode::USER_NOT_FOUND,
        ErrorCode::USER_PASSWORD_MISMATCH, ErrorCode::USER_PASSWORD_HASH_ERROR,
        ErrorCode::USER_SESSION_INVALID, ErrorCode::USER_ACCESS_DENIED, ErrorCode::USER_VERIFY_CODE_INVALID,
        ErrorCode::USER_BUSINESS_ERROR,
    }};
    for (const auto code : codes) {
        EXPECT_EQ(getServiceName(code), "userService");
        EXPECT_NE(error2String(code), "未知错误");
        const Chat2DataException error(code);
        EXPECT_EQ(std::string(error.what()), "[userService]: " + error2String(code));
    }
}

TEST(ErrorHandlerTest, ServiceNamesIncludeBothRangeBoundaries) {
    struct ServiceExpectation {
        int firstCode;  // 待验证服务区间的下界。
        int lastCode;  // 待验证服务区间的上界。
        const char* serviceName;  // 该区间预期返回的服务名称。
    };
    const std::array<ServiceExpectation, 7> services = {{
        {100, 199, "userService"},
        {200, 299, "fileService"},
        {300, 399, "dbService"},
        {400, 499, "excelService"},
        {500, 599, "notifyService"},
        {600, 699, "aiService"},
        {700, 799, "gatewayService"},
    }};

    for (const auto& service : services) {
        for (int value = service.firstCode; value <= service.lastCode; ++value) {
            SCOPED_TRACE(value);
            EXPECT_EQ(getServiceName(static_cast<ErrorCode>(value)), service.serviceName);
        }
    }
}

TEST(ErrorHandlerTest, NotifyErrorsHaveDescriptionsAndServiceNames) {
    const std::array<ErrorCode, 6> codes{{
        ErrorCode::NOTIFY_INVALID_ARGUMENT, ErrorCode::NOTIFY_CURL_INIT_ERROR,
        ErrorCode::NOTIFY_SEND_ERROR, ErrorCode::NOTIFY_WORKER_STOPPED,
        ErrorCode::NOTIFY_QUEUE_FULL, ErrorCode::NOTIFY_BUSINESS_ERROR,
    }};
    for (const auto code : codes) {
        EXPECT_EQ(getServiceName(code), "notifyService");
        EXPECT_NE(error2String(code), "未知错误");
        const Chat2DataException error(code);
        EXPECT_EQ(std::string(error.what()), "[notifyService]: " + error2String(code));
    }
}

TEST(ErrorHandlerTest, FileErrorsHaveDescriptionsAndServiceNames) {
    for (int value = 200; value <= 219; ++value) {
        const auto code = static_cast<ErrorCode>(value);
        EXPECT_EQ(getServiceName(code), "fileService");
        EXPECT_NE(error2String(code), "未知错误");
        const Chat2DataException error(code);
        EXPECT_EQ(std::string(error.what()), "[fileService]: " + error2String(code));
    }
}

TEST(ErrorHandlerTest, ExcelErrorsHaveDescriptionsAndServiceNames) {
    const std::array<ErrorCode, 9> codes = {{
        ErrorCode::EXCEL_INVALID_ARGUMENT, ErrorCode::EXCEL_FILE_OPEN_ERROR,
        ErrorCode::EXCEL_WORKSHEET_NOT_FOUND, ErrorCode::EXCEL_PARSE_ERROR,
        ErrorCode::EXCEL_RPC_START_ERROR, ErrorCode::EXCEL_REGISTER_ERROR,
        ErrorCode::EXCEL_BUSINESS_ERROR, ErrorCode::EXCEL_SERVER_NOT_RUNNING,
        ErrorCode::EXCEL_TEMP_FILE_ERROR,
    }};
    for (const auto code : codes) {
        EXPECT_EQ(getServiceName(code), "excelService");
        EXPECT_NE(error2String(code), "未知错误");
        const Chat2DataException error(code);
        EXPECT_EQ(std::string(error.what()), "[excelService]: " + error2String(code));
    }
}

TEST(ErrorHandlerTest, ValuesOutsideAllServiceRangesHaveUnknownService) {
    const std::array<int, 6> unknownCodes = {{
        std::numeric_limits<int>::min(), -1, 1, 99, 800, std::numeric_limits<int>::max(),
    }};
    for (const auto value : unknownCodes) {
        SCOPED_TRACE(value);
        EXPECT_EQ(getServiceName(static_cast<ErrorCode>(value)), "未知服务");
    }
}

TEST(Chat2DataExceptionTest, FormatsSuccessfulOperation) {
    const Chat2DataException exception(ErrorCode::SUCCESS);
    EXPECT_STREQ(exception.what(), "[操作成功]: 操作成功");
}

TEST(Chat2DataExceptionTest, ReturnsOriginalSuccessServiceAndUnknownCodes) {
    const std::array<int, 12> codes = {{
        std::numeric_limits<int>::min(), -1, 0, 99, 100, 199, 400, 699, 700, 799, 800,
        std::numeric_limits<int>::max(),
    }};
    for (const auto value : codes) {
        SCOPED_TRACE(value);
        const auto errorCode = static_cast<ErrorCode>(value);
        const Chat2DataException exception(errorCode);
        EXPECT_EQ(exception.getErrorCode(), errorCode);
    }
}

TEST(Chat2DataExceptionTest, CanReadErrorCodeWhenCaught) {
    const auto errorCode = static_cast<ErrorCode>(700);
    try {
        throw Chat2DataException(errorCode);
    } catch (const Chat2DataException& exception) {
        EXPECT_EQ(exception.getErrorCode(), errorCode);
        EXPECT_STREQ(exception.what(), "[gatewayService]: 未知错误");
        return;
    }
    FAIL() << "Chat2DataException was not caught";
}

TEST(Chat2DataExceptionTest, FormatsMessagesForEveryService) {
    const std::array<std::pair<int, const char*>, 7> messages = {{
        {199, "[userService]: 未知错误"},
        {200, "[fileService]: 文件服务参数无效"},
        {300, "[dbService]: 数据库配置或参数无效"},
        {400, "[excelService]: Excel解析服务参数无效"},
        {599, "[notifyService]: 未知错误"},
        {699, "[aiService]: 未知错误"},
        {700, "[gatewayService]: 未知错误"},
    }};
    for (const auto& message : messages) {
        SCOPED_TRACE(message.first);
        const Chat2DataException exception(static_cast<ErrorCode>(message.first));
        EXPECT_STREQ(exception.what(), message.second);
    }
}

TEST(Chat2DataExceptionTest, FormatsUnknownServiceAndUnknownDescription) {
    const Chat2DataException exception(static_cast<ErrorCode>(std::numeric_limits<int>::min()));
    EXPECT_STREQ(exception.what(), "[未知服务]: 未知错误");
}

TEST(Chat2DataExceptionTest, CanBeCaughtAsStandardException) {
    try {
        throw Chat2DataException(static_cast<ErrorCode>(700));
    } catch (const std::exception& exception) {
        EXPECT_STREQ(exception.what(), "[gatewayService]: 未知错误");
        return;
    }
    FAIL() << "Chat2DataException was not caught as std::exception";
}

TEST(Chat2DataExceptionTest, CopyRetainsMessageAfterOriginalIsDestroyed) {
    std::unique_ptr<Chat2DataException> copy;
    {
        const Chat2DataException original(ErrorCode::EXCEL_INVALID_ARGUMENT);
        copy = std::make_unique<Chat2DataException>(original);
        EXPECT_STREQ(copy->what(), original.what());
    }
    EXPECT_STREQ(copy->what(), "[excelService]: Excel解析服务参数无效");
    EXPECT_EQ(copy->getErrorCode(), ErrorCode::EXCEL_INVALID_ARGUMENT);
}

TEST(Chat2DataExceptionTest, RepeatedWhatCallsKeepMessagePointerValid) {
    const Chat2DataException exception(static_cast<ErrorCode>(199));
    const std::exception& base = exception;
    const char* message = base.what();
    for (int iteration = 0; iteration < 10; ++iteration) {
        EXPECT_EQ(base.what(), message);
        EXPECT_STREQ(message, "[userService]: 未知错误");
    }
}

}  // namespace
}  // namespace chat2Data
