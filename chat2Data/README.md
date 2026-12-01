# chat2Data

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

## 网关接口层（当前阶段）

`svc_gatewayService/gatewayServiceImpl.h` 和 `.cc` 在 `GatewayService` 命名空间中定义并绑定 API.md 的 30 条路由。
仅 `GET /health` 实现实际响应，字段为 `status`、`service` 和运行时 Unix 秒级 `timestamp`。
其余 29 个方法保留接口定义，统一返回 HTTP 501 文本占位响应，不伪造业务 `errorCode` 或后端结果。
接口对象由 `GatewayServer` 使用 `std::unique_ptr` 独占管理，构造前初始化 bitelog，并注入非空的
`biterpc::SvcChannels` 和
`bitesvc::SvcWatcher`；构造函数只保存组件，不连接 Etcd 或启动监控。
静态资源使用可执行文件所在目录下的 `www`，完整路径解析失败时回退到 `/www`。
路由绑定时挂载静态目录；目录不存在时记录警告，仍然注册全部 API。
路由绑定只在监听前串行调用一次；命名路径参数 `:fileId` 对应 API.md 的 `{fileId}`。

`GatewayServer` 构造时保存监听配置，由友元 `GatewayServerBuilder` 通过私有 setter 移入 HTTP 和接口实例。
路由通过 `[this]` 访问接口对象；服务器独占组件，先停止并回收 HTTP 线程，再销毁 HTTP 路由和接口对象。
组件只能在绑定路由前注入；`bindRoutes()` 在停止状态下重复调用不会重复注册。
`start()` 启动成功或已经运行时返回 `true`，端口绑定或监听启动失败返回 `false`；组件未就绪时抛出异常。
`stop()` 完整停止 HTTP 和服务发现，等待已有 HTTP 请求结束后取消监控并回收初始化线程。
重复停止安全，析构时调用同一停止流程；运行状态直接查询 httplib，不另外维护原子标记。
`GatewayServerBuilder` 保存信道管理器、服务发现对象和构建结果，设置 HTTP 读写超时为 300 秒。
重复 `build()` 复用同一服务器，已停服则重新启动；成功构建后禁止修改配置。
首次构建失败时清理本次成员状态，允许修改配置后重试。
`SvcWatcher` 已提供幂等的 `stop()`：唤醒连接重试，等待初始化阶段退出，再取消监控并等待在途回调完成。
探测和快照 RPC 设置 1 秒超时；停止后的监控对象不能重新启动，重新监控时创建新实例。
网关持有服务发现初始化线程，公开 `stop()` 就会先调用监控的 `stop()`，再 `join()`。
即使 HTTP 未启动或已经意外结束，也会停止尚在初始化或重连的监控。
同一服务器再次 `start()` 时重新创建 `SvcWatcher` 和 `SvcChannels`，读取新的服务快照，
避免停服期间丢失下线事件后沿用过期节点。接口对象地址保持不变，只在 HTTP 尚未监听时更新组件引用。
Builder 成功构建后释放临时组件引用，保留服务器和配置；重复 `build()` 复用服务器并恢复服务发现。
启动失败会同时回收 HTTP 和服务发现，修正端口等问题后可以重试。
停止操作必须在控制线程中执行，不能放到信号处理函数、初始快照回调或事件回调中。
`main.cc` 定义 gflags 配置并处理 SIGINT/SIGTERM；信号处理函数只记录信号，主循环完成日志和停服操作。
CMake 目标包括接口库 `gateway_service_impl`、服务器库 `gateway_server` 和可执行目标 `gateway_service`。
构建时显式指定既有脚手架的安装前缀，避免误用仓库内的其他源码副本。

## 单独使用服务发现停止接口

已有的 `std::shared_ptr<bitesvc::SvcWatcher> watcher` 可以按以下顺序管理初始化线程：

```cpp
std::thread initialization([watcher] { watcher->watch(); });
// 正常退出阶段：先让连接等待或事件监控结束，再回收调用方创建的线程。
watcher->stop();
initialization.join();
```

`stop()` 返回后不会再发起业务回调，但调用方创建的线程仍由调用方负责 `join()`。
并发和重复 `stop()` 会串行化底层取消操作，避免重复回收同一个事件线程。

脚手架的停止接口测试位于 `cpp-microservice-scaffold/test/etcd/svcWatcherTest.cc`，可在容器中运行：

```bash
cmake -S /home/dev/workspace/cpp-microservice-scaffold/test/etcd \
    -B /home/dev/workspace/cpp-microservice-scaffold/test/etcd/build \
    -DCMAKE_PREFIX_PATH=/home/dev/workspace/cpp-microservice-scaffold/install-release
cmake --build /home/dev/workspace/cpp-microservice-scaffold/test/etcd/build --target svc_watcher_test -j 2
/home/dev/workspace/cpp-microservice-scaffold/test/etcd/svcWatcherTest
```

网关完整停止与重启测试可通过以下命令运行，覆盖重复和并发停止、Etcd 不可达、
原实例多轮启停、首次启动和重启失败回滚，以及真实 Etcd 的快照刷新和事件恢复：

```bash
cmake --build /home/dev/workspace/llm-microservice-data-platform/chat2Data/build \
    --target chat2_data_gateway_server_test -j 2
ctest --test-dir /home/dev/workspace/llm-microservice-data-platform/chat2Data/build \
    -R '^chat2_data_gateway_server_test$' --output-on-failure
```

本轮网关 8 个用例的功能断言通过，7 个离线用例单独运行时包含泄漏检查也通过；
整组运行仍由 LeakSanitizer 报告 23,259 字节未释放而返回失败，堆栈位于 gRPC 内部，根因待确认。

实时事件测试默认使用 `http://dev-etcd:2379`，可通过 `ETCD_TEST_ENDPOINT` 覆盖。
测试默认启用 AddressSanitizer 和 UndefinedBehaviorSanitizer。当前 14 个功能用例的断言全部通过，
但整组运行的 LeakSanitizer 仍报告 93,036 字节未释放，堆栈位于 gRPC 内部，根因尚未完全确认。
因此测试进程仍返回非零，不能把功能断言通过视为无泄漏验证通过；保留检测，不添加屏蔽规则。


## 启动网关

在 chat2Data 模块目录构建后运行：

```bash
./build/svc_gatewayService/gatewayService --gateway_host=0.0.0.0 --gateway_port=9000 \
    --etcd_addr=http://dev-etcd:2379 --log_level=2
```

默认服务名依次为 `userService`、`FileService`、`DataBaseService`、`AIService`，可通过
`--user_service`、`--file_service`、`--db_service`、`--ai_service` 覆盖。
`--gateway_port=0` 可由系统分配端口，实际端口会写入启动日志。
日志参数还包括 `--log_async`、`--log_format`、`--log_path`。
`GET /health` 表示 HTTP 网关可用，不代表四个后端业务服务或 Etcd 均已就绪。
按 Ctrl+C 或发送 SIGTERM 时，主线程会停止 HTTP 服务后退出。

## 构建与测试

本模块沿用现有脚手架的 C++17 标准；公共工具不需要启动服务或链接整个脚手架。

```bash
cmake -S . -B build -DBUILD_TESTING=ON \
    -DCMAKE_PREFIX_PATH=/home/dev/workspace/cpp-microservice-scaffold/install-release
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
