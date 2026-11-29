#pragma once

#include <string>

namespace chat2Data {

/**
 * @brief 提供项目公共工具方法。
 * @details 类本身没有成员变量；UUID 状态保存在方法内的 static 计数器和 thread_local 随机引擎中。
 */
class Utils {
public:
    /**
     * @brief 生成前 6 字节随机、后 2 字节递增的项目 UUID。
     * @details 8 字节数据以小写十六进制编码，再插入两个下划线，结果共 18 个字符：
     *          xxxx_xxxxxxxx_yyyy，前两组分别表示 2 字节和 4 字节随机数据，末组表示 2 字节序号。
     *          每个线程首次调用时从操作系统随机源播种梅森旋转引擎，后续调用复用该线程的引擎。
     *          序号由进程内所有线程共享的原子计数器分配，从 0000 开始，到 ffff 后回到 0000。
     *          并发调用按原子操作的顺序取得序号，函数返回顺序可能不同；进程重启后序号重新从零开始。
     * @return 拥有独立存储空间的 xxxx_xxxxxxxx_yyyy 字符串，各组不足宽度时在左侧补零。
     * @throws std::exception 操作系统随机源不可用或字符串构造失败时向上传播异常。
     * @note 随机前缀用于区分计数回绕或不同进程产生的结果，不提供跨进程的严格唯一性保证。
     */
    static std::string uuid();
};

}  // namespace chat2Data
