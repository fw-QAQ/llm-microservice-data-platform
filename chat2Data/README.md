# chat2Data 公共工具

实现位于 `common/errorHandler.h` 和 `common/errorHandler.cc`，接口使用 `chat2Data` 命名空间。
目前仅定义 `ErrorCode::SUCCESS = 0`，其余子服务保留错误码和描述映射的注释区域。

- `error2String` 通过 `std::unordered_map` 查询描述；未定义的错误码返回“未知错误”。
- `getServiceName` 对 SUCCESS 直接返回“操作成功”；其余按 100~799 的七个服务区间识别服务，范围外返回“未知服务”。
- `Chat2DataException` 保存错误码和格式化消息，不重复保存原始描述；`getErrorCode() const noexcept` 返回原始错误码。
- `what()` 返回对象持有的“[服务名称]: 错误描述符”消息，SUCCESS 对应“[操作成功]: 操作成功”。

## UUID

`common/utils.h` 中的 `chat2Data::Utils::uuid()` 将 8 字节数据编码为 `xxxx_xxxxxxxx_yyyy` 格式的 18 字符字符串。
前 6 字节来自线程独立的 `std::mt19937`，使用操作系统 `/dev/urandom` 播种；后 2 字节来自进程内共享的原子计数器。
计数从 `0000` 开始，到 `ffff` 后回到 `0000`，进程重启时重新从零开始。类本身仅提供静态方法，没有成员变量。
随机源不可用时异常向上传播，初始化失败后可以重试；不返回缺少随机数据的标识。

## 构建与测试

本模块沿用现有脚手架的 C++17 标准；公共工具不需要启动服务或链接整个脚手架。

```bash
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
```

可执行文件直接生成在各自测试源码目录；编译中间文件仍由现有 CMake 构建目录管理。
在模块根目录完成首次配置后，可进入对应目录单独编译并直接运行：

```bash
cd /home/dev/workspace/chat2DataProj/chat2data-tech/chat2Data/test/other/errorHandler
cmake --build /home/dev/workspace/llm-microservice-data-platform/chat2Data/build --target chat2_data_error_handler_test
./errorHandlerTest

cd /home/dev/workspace/chat2DataProj/chat2data-tech/chat2Data/test/other/uuid
cmake --build /home/dev/workspace/llm-microservice-data-platform/chat2Data/build --target chat2_data_uuid_test
./uuidTest
```

CTest 使用相同的测试可执行文件和测试目录；生成的二进制文件不纳入 Git 版本管理。

源码在 `/home/dev/workspace/llm-microservice-data-platform/chat2Data` 中进行版本管理。
工作区 `/home/dev/workspace/chat2DataProj/chat2data-tech/chat2Data` 的 `common`、`test`、`CMakeLists.txt`
链接到本模块，任务文档保留在工作区原来的 `prompt/common/` 中。
