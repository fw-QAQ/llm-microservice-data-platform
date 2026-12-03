#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <locale>
#include <random>
#include <sstream>

#include "utils.h"

namespace chat2Data {

std::string Utils::uuid() {
    //1.确定 UUID 字节布局，并准备跨线程共享的原子序号
    constexpr std::size_t RANDOM_BYTE_COUNT = 6;  // 随机内容共 6 字节，编码后占 12 个十六进制字符。
    constexpr std::size_t FIRST_GROUP_BYTE_COUNT = 2;  // 前 2 字节组成 xxxx，其余 4 字节组成 xxxxxxxx。
    constexpr int BYTE_HEX_WIDTH = 2;  // 单字节范围为 00~ff，固定输出两个字符。
    constexpr int SEQUENCE_HEX_WIDTH = 4;  // 16 位序号范围为 0000~ffff，固定输出四个字符。
    constexpr unsigned int MAX_RANDOM_BYTE = std::numeric_limits<std::uint8_t>::max();

    // 函数局部 static 状态由同一进程的全部调用共享，初始化只发生一次。
    // 使用无符号 16 位原子类型，使并发递增不会丢失更新，达到上限后按 65536 回绕。
    static std::atomic<std::uint16_t> sequence{0};

    //2.准备线程独立的随机引擎，首次使用时从操作系统随机源播种
    // mt19937 内部状态在生成随机数时会变化，因此每个线程独立保存自己的引擎。
    // thread_local 使该线程只在首次调用时播种，后续调用沿用随机序列并避免共享引擎的数据竞争。
    thread_local std::mt19937 engine = [] {
        // 显式读取容器的操作系统随机设备；打开或读取失败时异常向上传播。
        // 局部随机源只用于初始化，引擎构造完成后不再持有其设备资源。
        std::random_device randomSource("/dev/urandom");
        // 多次获取种子数据，交给 seed_seq 混合后初始化梅森旋转引擎的状态。
        std::seed_seq seed{
            randomSource(), randomSource(), randomSource(), randomSource(),
            randomSource(), randomSource(), randomSource(), randomSource(),
        };
        return std::mt19937(seed);
    }();
    // 每次均匀抽取 0~255 范围内的单字节数值；使用整数类型进行十六进制输出。
    std::uniform_int_distribution<unsigned int> byteDistribution(0, MAX_RANDOM_BYTE);

    //3.按固定区域设置和十六进制宽度生成随机前缀，保证输出格式不受全局 locale 影响
    std::ostringstream uuidStream;
    // 固定区域设置，避免全局 locale 的数字分组等规则改变 UUID 的字符格式。
    uuidStream.imbue(std::locale::classic());
    // 流写入失败时抛出异常，防止将不完整的格式化结果作为有效 UUID 返回。
    uuidStream.exceptions(std::ios::badbit | std::ios::failbit);
    // hex 使用小写十六进制，setfill 指定宽度不足时补零；setw 只作用于紧随其后的输出。
    uuidStream << std::hex << std::setfill('0');
    for (std::size_t index = 0; index < RANDOM_BYTE_COUNT; ++index) {
        // 两个随机字节编码为 xxxx 后插入分隔符，随后四个随机字节编码为 xxxxxxxx。
        if (index == FIRST_GROUP_BYTE_COUNT) {
            uuidStream << '_';
        }
        // 每个字节都重新设置宽度，使 0x05 等数值也保留为两个字符 05。
        uuidStream << std::setw(BYTE_HEX_WIDTH) << byteDistribution(engine);
    }

    //4.取出本次序号并追加到随机前缀，随机部分用于降低进程重启或计数回绕后的碰撞概率
    // fetch_add 返回递增前的序号，所以进程第一次分配取得 0000。
    // relaxed 只保证序号分配的原子性；这里不依靠该计数器同步其他共享数据。
    // 原子分配顺序不等于函数返回顺序，不能据此推断不同线程完成生成的先后。
    const auto currentSequence = sequence.fetch_add(1, std::memory_order_relaxed);
    // 加入第二个下划线，再将序号左补零至四位，得到 xxxx_xxxxxxxx_yyyy。
    uuidStream << '_' << std::setw(SEQUENCE_HEX_WIDTH) << currentSequence;
    // str() 返回独立字符串，局部字符串流销毁后返回值仍然有效。
    return uuidStream.str();
}

std::string Utils::bcryptBase64Encode(const std::string& data) {
    //1.使用 bcrypt 专用字母表；每个编码字符表示六位，输出不使用标准 Base64 的 = 填充
    constexpr char ALPHABET[] = "./ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    constexpr unsigned int BITS_PER_BYTE = 8;
    constexpr unsigned int BITS_PER_CHARACTER = 6;
    constexpr std::uint32_t CHARACTER_MASK = (1U << BITS_PER_CHARACTER) - 1;
    std::string encoded;
    std::uint32_t buffer = 0;
    unsigned int bitCount = 0;

    //2.按字节顺序收集数据，从高位开始每六位取一次索引；无符号类型避免高位字节发生符号扩展
    for (const unsigned char byte : data) {
        buffer = (buffer << BITS_PER_BYTE) | byte;
        bitCount += BITS_PER_BYTE;
        while (bitCount >= BITS_PER_CHARACTER) {
            bitCount -= BITS_PER_CHARACTER;
            encoded += ALPHABET[(buffer >> bitCount) & CHARACTER_MASK];
        }
    }

    //3.不足六位的末尾数据在低位补零后编码，16 字节盐的 128 位因此得到 22 个字符
    if (bitCount != 0) {
        encoded += ALPHABET[(buffer << (BITS_PER_CHARACTER - bitCount)) & CHARACTER_MASK];
    }
    return encoded;
}

}  // namespace chat2Data
