# chat2Data

实现位于 `common/errorHandler.h` 和 `common/errorHandler.cc`，接口使用 `chat2Data` 命名空间。
已定义 `ErrorCode::SUCCESS = 0` 和用户服务的业务错误码；其余子服务保留错误码及描述映射区域。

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

`svc_gatewayService/gatewayServiceImpl.h` 和 `.cc` 在 `GatewayService` 命名空间中定义并绑定 API.md 的 32 条路由。
`GET /health` 返回 `status`、`service` 和运行时 Unix 秒级 `timestamp`。
九个用户接口已通过 `UserService_Stub` 调用对应 RPC，处理函数使用任务约定的 `handle*` 命名。
退出登录和获取用户信息先调用 `IsSessionValid`，鉴权失败立即结束；用户信息接口按 API.md
使用 POST 查询参数，并将 `userId` 原样传给用户业务层处理资料访问权限。
十一个文件接口通过共用 `authenticateSession` 鉴权，再调用 `FileService_Stub`；用户身份来自鉴权结果。
上传和下载使用 brpc attachment 保留二进制内容；下载先查询详情取得原文件名。
新增 `GET /api/file/sqlite/info` 返回 FastDFS ID，`GET /api/file/worksheet/tables` 返回工作表表名映射。
文件服务已接入数据库 RPC 完成导入、预览和删除。`POST /api/file/chat/map` 由网关顺序调用文件详情查询、
AI 会话绑定和 Excel 文件入口更新。SQLite 只执行前两步。详见[绑定顺序和重试](svc_fileService/README.md#文件与会话关联)。
五个数据库 HTTP 接口已接入数据库服务。网关通过 `AIService_Stub` 获取模型、创建会话、查询列表、
读取历史和删除会话。`POST /api/ai/sendStreamMessage` 验证登录后通过 HTTP 向 AI 服务发送消息，
逐块转发 SSE，具体约定见[流式发送](#流式发送)。
创建会话时默认 `sessionType=excel`，数据库场景传 `database` 和 JSON 字符串 `dbConnectionInfo`。
会话列表包含场景和摘要。数据库连接信息可能含密码，网关只在本人读取该会话历史时返回，并设置
`Cache-Control: no-store`。
接口对象由 `GatewayServer` 使用 `std::unique_ptr` 独占管理，构造前初始化 bitelog，并注入非空的
`biterpc::SvcChannels` 和
`bitesvc::SvcWatcher`；构造函数只保存组件，不连接 Etcd 或启动监控。
网关可执行文件输出到 `svc_gatewayService/build/gatewayService`；静态资源使用同目录下的 `www`，
即 `svc_gatewayService/build/www`，完整路径解析失败时回退到 `/www`。
前端源码位于 `svc_gatewayService/www`，运行时需放置或链接到可执行文件旁的 `www`；
来源、许可证和本地适配记录见 `svc_gatewayService/frontendSource.md`。
JSON 读写复用当前脚手架的 `bitejson::unserialize/serialize`（位于 `json_util.h/.cc`）。
网关仅检查字段是否存在以及 JSON 类型；邮箱、密码等业务取值约束由用户业务层负责。
请求 ID 必须是非空字符串；用户信息查询中的三个参数必须各出现一次。
HTTP 结构错误使用 HTTP 400 和 API.md 的 `errorCode=400`；节点或 RPC 故障使用 HTTP 503 和
`errorCode=503`；无效后端响应或序列化失败使用 HTTP 500 和 `errorCode=500`。
用户、文件、数据库和 AI RPC 的业务错误使用 HTTP 200，并保留后端业务码和描述；鉴权判定无效使用 HTTP 401 和
`USER_SESSION_INVALID=113`。HTTP 状态与业务错误码分别设置，删除文件成功返回“删除成功”，其他成功描述为空。
每次用户 RPC 设置 5000 毫秒超时并关闭自动重试，避免重复注册、发验证码或创建登录会话。
文件、数据库和 AI RPC 各自使用 30000 毫秒超时，同样关闭自动重试。
HTTP 响应沿用入口的 requestId，网关不再比较后端响应的 request_id；通信失败和业务错误仍正常处理。
路由绑定时挂载静态目录；目录不存在时记录警告，仍然注册全部 API。
路由绑定只在监听前串行调用一次；命名路径参数 `:fileId` 对应 API.md 的 `{fileId}`。

`GatewayServer` 构造时保存监听配置，由友元 `GatewayServerBuilder` 通过私有 setter 移入 HTTP 和接口实例。
路由通过 `[this]` 访问接口对象；服务器独占组件，先停止并回收 HTTP 线程，再销毁 HTTP 路由和接口对象。
组件只能在绑定路由前注入；`bindRoutes()` 在停止状态下重复调用不会重复注册。
`start()` 启动成功或已经运行时返回 `true`，端口绑定或监听启动失败返回 `false`；组件未就绪时抛出异常。
`stop()` 完整停止 HTTP 和服务发现，等待已有 HTTP 请求结束后取消监控并回收初始化线程。
重复停止安全，析构时调用同一停止流程；运行状态直接查询 httplib，不另外维护原子标记。
`isRunning()` 和 `getPort()` 查询不输出日志；运行状态由实际启停和监听线程退出时记录，
重复 `start()` 或已完整停止后的 `stop()` 不再重复打印相同状态。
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
根构建会从真实源码目录旁的 `../../cpp-microservice-scaffold/install-release` 查找已安装的脚手架，
从工作区的符号链接入口配置时也适用。其他安装位置可用 `CMAKE_PREFIX_PATH` 或 `bite_scaffold_DIR` 指定。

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
./svc_gatewayService/build/gatewayService --gateway_host=0.0.0.0 --gateway_port=9000 \
    --etcd_addr=http://dev-etcd:2379 --log_level=2
```

默认服务名依次为 `userService`、`FileService`、`DataBaseService`、`AiService`，可通过
`--user_service`、`--file_service`、`--db_service`、`--ai_service` 覆盖。
六个 RPC 服务的 main.cc 默认向 Etcd 公布 `172.18.0.6`，端口依次为用户 9001、通知 9002、
Excel 解析 9003、文件 9004、数据库 9005、AI 9006。启动时核对容器实际地址和外部参数文件。
用户、通知和其余服务分别使用 `--user_addr`、`--notify_addr`、`--service_addr` 覆盖注册地址。
浏览器通过虚拟机 IP 和映射端口访问网关，网关继续监听容器内的 `0.0.0.0:9000`。
`--gateway_port=0` 可由系统分配端口，实际端口会写入启动日志。
日志参数还包括 `--log_async`、`--log_format`、`--log_path`。
`GET /health` 表示 HTTP 网关可用，不代表四个后端业务服务或 Etcd 均已就绪。
按 Ctrl+C 或发送 SIGTERM 时，主线程会停止 HTTP 服务后退出。

## AI 会话服务

先在业务库建好 `tbl_fileInfo`，再使用 ODB 生成的 `data/sql/chatSessionEntity.sql` 创建会话表及文件外键。
服务启动不会自动建表。旧库升级前用 `SHOW CREATE TABLE tbl_chatSession` 核对字段和索引。
如果同时缺少 `bindingOrder` 和 `chatSession_file_order_i`，可在业务库执行一次以下增量更新。
即使创建的是空白会话，ODB 查询也会读取该字段，缺失时 MySQL 报 1054，AI 服务返回 601。

```sql
ALTER TABLE tbl_chatSession
  ADD COLUMN bindingOrder BIGINT UNSIGNED NOT NULL DEFAULT 0 AFTER fileId,
  ADD INDEX chatSession_file_order_i (fileId, bindingOrder);
```

ChatSDK 的 SQLite 文件保存会话和消息，重启时须继续使用同一个可写文件。
MySQL 保存用户归属和重连信息，Redis 按 `chat_session:<聊天会话 ID>` 缓存三天。
数据库连接信息按原始字符串保存，需要限制对 MySQL、Redis 的访问。

### 流式发送

网页调用 `POST /api/ai/sendStreamMessage`，传入 `requestId`、`sessionId`、`chatSessionId`、
`chatType`、`message` 和当前场景需要的字段。数据库会话建议传入 `dbType`，取值为 `MYSQL` 或 `SQLITE`。
旧版网页省略该字段时，网关额外查询一次会话历史，根据有无绑定文件区分 SQLite 和 MySQL。

网关验证登录后通过 HTTP 调用 AI 服务的 `POST /chat2Data.AiService.AIService/SendMessage`。
连接、读取和写入超时分别为 10、300 和 30 秒。网关不重试发送，以免重复执行 SQL 或发送邮件。
请求使用 `application/json`，按 `proto/aiService.proto` 填写 `request_id`、登录会话 `session_id`、
鉴权所得的 `user_id`、聊天会话 `chat_session_id`、场景 `chat_type` 和正文 `message`。
这个内部接口信任调用方提供的用户身份，只应对受信任的服务开放。

- `plain` 用于尚未绑定文件的 Excel 会话，SDK 自动保存用户问题和模型回复。
- `excel` 的 `file_id` 必须与会话绑定的文件一致。文件服务提供工作表名，查询使用 `excel_default`。
- `database` 传入 `db_type`（`MYSQL` 或 `SQLITE`）、`db_connect_id` 和以逗号分隔的 `table_name`。

分析会将表结构、每张表最多五行样本以及查询结果分阶段发给配置的模型。修改
`svc_aiService/prompt.md` 后需重新构建服务。用户问题、分析正文和带 `chartType` 的最终图表逐条保存。
若保存中断，已提交的消息会保留，可按聊天会话 ID 和保存阶段查日志。邮件请求复用最近一次完整分析，
通知服务受理表示进入发送队列，实际送达情况需查看通知服务日志。

开流前失败返回协议中的错误码。开流后每个 SSE 事件以空行结束，`data: ` 后是本次增量。
整轮保存完成后只发送一次 `data: [DONE]`。开流后出错会发送 `data: {"error":"错误描述"}` 并关闭流。
当前 brpc 对带字段的响应会记录 `response_attachment ... will be ignored`，
表示自动生成的普通响应被忽略。客户端只接收流式正文。

### 构建和测试

在 `chat2Data` 目录构建并启动服务。以下命令通过环境变量 `FLAGS_mysql_password` 和
`FLAGS_redis_password` 读取凭据。AI 进程启动时自动读取已导出的模型密钥，显式传入的参数优先。
缺少某项密钥时跳过对应的在线模型。修改配置后重启 AI 服务，再刷新网页获取模型列表。

| 环境变量 | 默认注册的模型 | 可选设置 |
| --- | --- | --- |
| `FLAGS_deepseek_key` | `deepseek-flash` | 使用 SDK 的 DeepSeek 服务地址 |
| `FLAGS_gpt_key` | `gpt-6-sol` | `FLAGS_gpt_endpoint` 可指定服务地址 |
| `FLAGS_qwen_key` | `qwen3.8-flash` | 使用 SDK 的 Qwen 服务地址 |
| 无需密钥 | `qwen2.5:7b` | `--ollama_model`、`--ollama_endpoint` 可覆盖本地配置 |

当前 SDK 的 GPT 和云端 Qwen 默认地址分别为 `api.hopeplay.online` 和 `maas.qianwenaiapi.com`。
调用前请确认密钥适用于相应服务。模型注册成功只表示本地配置已加载。

```bash
cmake -S . -B build/aiRelease -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build/aiRelease --target ai_service gateway_service chat2_data_ai_rpc_test chat2_data_gateway_ai_test
./build/aiRelease/svc_aiService/aiService --chat_db="$PWD/aiChat.db" --fromenv=mysql_password,redis_password
```

网关测试通过回环地址调用测试 RPC。流式测试使用本地模拟模型和通知服务，不会对外发信。
AI 集成测试使用 `CHAT2DATA_MYSQL_PASSWORD` 和
`CHAT2DATA_REDIS_PASSWORD`，在独立测试库中检查数据和缓存，缺少凭据时跳过依赖后端的用例。

```bash
ctest --test-dir build/aiRelease -R 'chat2_data_(gateway_ai|ai_rpc)_test' --output-on-failure
```

## Protobuf 代码生成

协议源码在真实 Git 仓库的 `chat2Data/proto` 中维护；工作区的 `notifyService.proto` 已链接到该目录。
`proto/CMakeLists.txt` 自动收集此目录下的 `.proto`，生成的 `.pb.h/.pb.cc` 统一放入 `proto/protoCode`。
`protoCode` 只放生成代码，CMake 缓存、对象文件和静态库统一使用根目录的 `build`。

新增或修改协议后执行：

```bash
cd /home/dev/workspace/llm-microservice-data-platform/chat2Data
cmake -S . -B build
cmake --build build --target chat2_data_proto_codegen
```

例如 `notifyService.proto` 会生成 `proto/protoCode/notifyService.pb.h` 和
`proto/protoCode/notifyService.pb.cc`。需要同时编译协议静态库时，构建 `chat2_data_proto` 目标。

仅生成这一个文件也可以直接使用 Protobuf 编译器：

```bash
mkdir -p proto/protoCode
protoc --proto_path=proto --cpp_out=proto/protoCode proto/notifyService.proto
```

其中 `--proto_path` 指定协议搜索目录，`--cpp_out` 指定生成代码目录。
不要将 `proto/protoCode` 用作 `cmake -B` 的构建目录，也无需在 `svc_userService/build` 重复配置项目。

## 构建与测试

本模块沿用现有脚手架的 C++17 标准；公共工具不需要启动服务或链接整个脚手架。

```bash
cmake -S . -B build -DBUILD_TESTING=ON \
    -DCMAKE_PREFIX_PATH=/home/dev/workspace/cpp-microservice-scaffold/install-release
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
```

当前容器中可省略上述 `CMAKE_PREFIX_PATH` 参数；从子模块独立配置网关时仍需显式传入安装位置。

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

用户网关测试位于 `test/svc_gatewayService/userService/gatewayUserServiceTest.cc`，使用本机真实
HTTP 和 brpc 监听、记录型用户服务覆盖九个接口的字段映射、结果格式、业务及通信错误、
JSON 类型、查询参数、鉴权短路和静态资源挂载，不依赖 MySQL、Redis 或 Etcd。
文件网关测试位于 `test/svc_gatewayService/fileService/gatewayFileServiceTest.cc`，目标名为
`chat2_data_gateway_file_test`，覆盖十一项 HTTP/RPC 转换、可信身份、二进制附件、分页及错误响应，
还会验证会话绑定的调用顺序、失败中止和重试。测试使用本地模拟 RPC 服务。

```bash
cmake --build build --target chat2_data_gateway_user_test
ctest --test-dir build -R '^chat2_data_gateway_user_test$' --output-on-failure
```

网关也支持单独配置，复用同一套 Proto 生成与链接规则：

```bash
cmake -S svc_gatewayService -B svc_gatewayService/build \
    -DCMAKE_PREFIX_PATH=/home/dev/workspace/cpp-microservice-scaffold/install-release
cmake --build svc_gatewayService/build --parallel 2
```


源码在 `/home/dev/workspace/llm-microservice-data-platform/chat2Data` 中进行版本管理。
工作区 `/home/dev/workspace/chat2DataProj/chat2data-tech/chat2Data` 的 `common`、`test`、`CMakeLists.txt`
链接到本模块，任务文档保留在工作区原来的 `prompt/common/` 中。
