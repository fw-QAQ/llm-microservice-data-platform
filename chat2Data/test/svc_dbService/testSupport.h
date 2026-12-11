#pragma once

#include <functional>

#include "errorHandler.h"

namespace databaseService {
namespace test {

/**
 * @brief 执行预期失败的操作，验证抛出项目异常且错误码匹配，供各数据库测试复用。
 * @param operation 应抛 Chat2DataException 的操作，在当前线程同步调用。
 * @param code 预期的项目错误码。
 * @note 未抛异常或错误码不符时记录 gtest 失败；其他异常继续交给 gtest 报告，不在此处吞掉。
 */
void expectError(const std::function<void()>& operation, chat2Data::ErrorCode code);

}  // namespace test
}  // namespace databaseService
