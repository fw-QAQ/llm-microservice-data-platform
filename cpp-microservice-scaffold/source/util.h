#pragma once

#include <cstddef>
#include <string>
#include <vector>
#include <random>
namespace biteutil
{

class STR
{
public:
    // 根据指定分隔符拆分字符串
    static void split(
        const std::string& str,
        const std::string& sep,
        std::vector<std::string>& result
    );
};

class Random
{
public:
    // 生成 32 字符的随机十六进制标识
    static std::string code();

    /**
     * @brief 生成指定长度的纯数字随机码，保留开头的零，各次调用的随机状态相互独立。
     * @param length 数字码长度，必须大于 0；验证码场景传入 6。
     * @return 由 0~9 组成的字符串，长度严格等于 length。
     * @throws std::invalid_argument length 为 0。
     */
    static std::string code(std::size_t length);
};

} // namespace biteutil
