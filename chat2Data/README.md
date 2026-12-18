<p align="center">
  <img src="./svc_gatewayService/www/images/favicon.svg" width="72" height="72" alt="chat2Data">
</p>

<h1 align="center">chat2Data</h1>

<p align="center">
  用自然语言分析 Excel、MySQL 和 SQLite 数据，在对话中查看图表、追问细节、回顾结果。
</p>

<p align="center">
  <a href="#分析示例">分析示例</a> ·
  <a href="#快速开始">快速开始</a> ·
  <a href="#系统架构">系统架构</a> ·
  <a href="#服务配置">服务配置</a> ·
  <a href="#接口示例">接口示例</a> ·
  <a href="#开发与测试">开发与测试</a> ·
  <a href="#常见问题">常见问题</a>
</p>

## 分析示例

> 2 月哪个地区的销售额环比增幅最大？用分组柱状图对比各地区 1 月和 2 月的销售额。

在「智能Excel助手」中上传 `销售明细.xlsx`，预览工作表后选定模型，发送上面的问题。可将下表复制到空白工作簿中试用，第一行保留为表头。

| 月份 | 地区 | 销售额 |
| --- | --- | ---: |
| 1 月 | 华东 | 12000 |
| 1 月 | 华南 | 8000 |
| 2 月 | 华东 | 14400 |
| 2 月 | 华南 | 10400 |

**华南的增幅最大**，从 8,000 元增至 10,400 元，增长 **30%**。同期华东增长 **20%**。

接着问「如果按增长金额排名，结论还一样吗？」这次两个地区应当并列，销售额都增加了 **2,400 元**。

| 数据源 | 网页入口 | 使用方式 |
| --- | --- | --- |
| Excel | 智能Excel助手 | 上传 `.xlsx`，预览工作表，按文件发起分析 |
| MySQL | 智能DB助手 | 填写连接信息，从已有数据库选择表 |
| SQLite | 智能DB助手 | 上传 `.db` 文件，建立连接后选择表 |

默认单个上传文件上限为 10 MiB，可用 `--max_file_bytes` 调整。分析过程通过 Server-Sent Events（SSE）逐段返回。可以在「结果分析」中查看图表，从「历史会话」继续提问，也可以请求将最近一次完整分析发送到邮箱。

## 快速开始

**已有运行环境**时，打开网关的 `/register.html` 注册账号，或从 `/login.html` 登录。页面和 API 使用同一个地址。在虚拟机中部署时，浏览器使用虚拟机的 IP 和映射到网关的宿主机端口。

**从源码构建**时，以下命令适用于已安装项目依赖的 Linux 开发环境。先进入仓库的 `chat2Data/` 目录，后续命令均在这里执行。

### 1. 准备依赖

| 类别 | 依赖 |
| --- | --- |
| 编译与代码生成 | C++17、CMake 3.16+、pkg-config、Protobuf 与 `protoc`、ODB 编译器与 `libodb-mysql` |
| 基础组件 | 已安装的 `bite_scaffold`（含 brpc 和服务发现）、同仓库的 [ChatSDK](../cpp-ai-chat-sdk/) |
| 数据与网络 | MySQL 客户端开发库、SQLite3、OpenXLSX 与 miniz、cpp-httplib、libcurl、OpenSSL、libxcrypt |
| 运行服务 | Etcd、MySQL、Redis、FastDFS Tracker 和 Storage、至少一个可用模型。邮件功能还需 SMTP |

[CMake 入口](./CMakeLists.txt) 会在仓库同级的 `cpp-microservice-scaffold/install-release` 查找脚手架。安装在其他位置时，给配置命令追加 `-DCMAKE_PREFIX_PATH=/path/to/install-release`。外部脚手架的 RPC 和 FastDFS 适配见[补丁说明](./patches/README.md)。

### 2. 构建并试跑网关

```bash
cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build build/release --target gateway_service --parallel 2

# 网关在可执行文件旁查找 www，保留已有目录或符号链接。
if [ ! -e svc_gatewayService/build/www ] && [ ! -L svc_gatewayService/build/www ]; then
    ln -s ../www svc_gatewayService/build/www
fi

./svc_gatewayService/build/gatewayService \
    --gateway_host=127.0.0.1 --gateway_port=9000 --etcd_addr=http://dev-etcd:2379
```

在同一环境的另一个终端检查网关和前端资源。

```bash
curl -fsS http://127.0.0.1:9000/health
curl -fsS -o /dev/null -w '%{http_code}\n' http://127.0.0.1:9000/login.html
```

预期健康检查返回 `"status":"healthy"`、`"service":"GatewayService"` 和秒级 `timestamp`，登录页返回 `200`。这两项检查只覆盖 HTTP 服务和静态资源。登录、上传与分析还需启动下文的业务服务。

在 Docker 中通过端口映射访问时，将 `--gateway_host` 设为 `0.0.0.0` 并发布容器的 `9000` 端口。切换监听地址前，先用 `Ctrl+C` 停止试跑的网关。

### 3. 构建业务服务并准备数据库

```bash
cmake --build build/release --parallel 2
```

构建会生成实体映射和建表 SQL。服务启动时不会自动创建业务表。**首次部署到空库**时，创建 MySQL 业务库（默认名为 `chat2Data`），按顺序检查并导入 `data/sql/` 下的脚本。

| 顺序 | 脚本 | 用途 |
| --- | --- | --- |
| 1 | `userEntity.sql`、`sessionEntity.sql` | 用户、登录会话 |
| 2 | `fileInfoEntity.sql` | 上传文件及存储标识 |
| 3 | `worksheetEntity.sql`、`chatSessionEntity.sql` | 工作表映射和聊天会话，外键依赖文件表 |

> [!WARNING]
> `userEntity.sql` 和 `sessionEntity.sql` 包含 `DROP TABLE IF EXISTS`。**已有数据的库请勿重跑初始化脚本。** 升级前备份并核对表结构，旧版会话表的 `bindingOrder` 字段及索引按[增量迁移说明](./svc_fileService/README.md#会话表部署)处理。

准备好数据库后，按照[服务配置](#服务配置)启动后端，再登录网页完成一次[示例分析](#分析示例)。

## 系统架构

网关负责网页、HTTP 接口和登录鉴权。六个后端服务向 Etcd 注册，常规调用通过 brpc 和 Protobuf 完成。下图展示一次 Excel 分析的主要调用，箭头指向被调用方。

```mermaid
flowchart LR
    Web["浏览器"] -->|HTTP| GW["网关"]
    GW -->|校验登录| User["用户服务"]
    GW -->|上传与预览| File["文件服务"]
    File -->|解析工作表| Excel["Excel 解析服务"]
    File -->|导入数据| DB["数据库服务"]
    GW -->|发送消息| AI["AI 服务"]
    AI -->|工作表映射| File
    AI -->|表结构、采样与查询| DB
    AI -->|生成 SQL 与总结| Model["语言模型"]
    AI -->|按需发送结果| Mail["通知服务"]
```

1. **导入**　文件服务将原件保存到 FastDFS。解析服务凭存储 ID 下载工作簿，识别表头和列类型。数据库服务把各工作表导入 MySQL。
2. **查询**　AI 服务按文件读取工作表映射，取表结构和每张表最多 5 行样本，让模型生成 SQL。SQL 通过校验后交给数据库服务执行。
3. **回答**　模型根据查询结果生成解释和图表配置。网关通过 HTTP 转发 AI 服务的 SSE 数据，浏览器逐段呈现结果。

MySQL 和 SQLite 会话直接使用所选连接与数据表，跳过 Excel 工作表解析。SQLite 文件由数据库服务从 FastDFS 下载。

> [!IMPORTANT]
> 选择外部模型前，确认表结构、样本和查询结果允许发送给该模型。数据库连接信息可能包含密码，会保存在 MySQL 和 Redis 中。当前共享连接 `excel_default` 的[表级权限检查尚不完整](./svc_dbService/README.md#待修复的-excel_default-共享连接表级鉴权问题)，请在隔离环境中使用测试数据，避免向互不信任的用户开放共享实例。

## 服务配置

下表列出各进程的默认端口和 **Etcd 注册名**。注册名区分大小写，配置服务发现时请使用表中的拼写。点击服务名可查看对应的实现或部署说明。

| 服务 | 端口 | 注册名 | CMake 目标 | 地址参数 |
| --- | ---: | --- | --- | --- |
| [网关](./svc_gatewayService/gatewayServiceImpl.cc) | 9000 | 无 | `gateway_service` | `--gateway_host` 和 `--gateway_port` 控制监听 |
| [用户](./svc_userService/README.md) | 9001 | `userService` | `user_service` | `--user_addr` |
| [通知](./svc_notifyService/README.md) | 9002 | `NotifyService` | `notify_service` | `--notify_addr` |
| [Excel 解析](./svc_excelParserService/README.md) | 9003 | `ExcelParserService` | `excel_parser_service` | `--service_addr` |
| [文件](./svc_fileService/README.md) | 9004 | `FileService` | `file_service` | `--service_addr` |
| [数据库](./svc_dbService/README.md) | 9005 | `DataBaseService` | `db_service` | `--service_addr` |
| [AI](./svc_aiService/main.cc) | 9006 | `AiService` | `ai_service` | `--service_addr` |

### 地址与凭据

- **服务发现**　开发环境默认连接 `http://dev-etcd:2379`。通知服务用 `--registry_addr` 注册，用户服务用 `--registry_addr` 注册、用 `--etcd_addr` 发现依赖，其余服务使用 `--etcd_addr`。
- **节点地址**　六个后端默认公布 `172.18.0.6` 和各自的端口，适用于当前同容器部署。换机器或拆分容器后，按上表分别传入调用方可达的 `IP:端口`。用户、通知和其余后端的监听端口分别由 `--user_port`、`--notify_port` 和 `--listen_port` 指定，需与公布地址匹配。
- **数据服务**　默认地址为 `dev-mysql:3306`、`dev-redis:6379` 和 `dev-tracker:22122`。按需覆盖 `--mysql_host`、`--redis_host` 和 `--fdfs_trackers`。文件、解析、数据库三个服务应连接同一套 FastDFS。
- **凭据**　以下命令使用 gflags 的 `--fromenv`。在对应终端预先导出 `FLAGS_mysql_password` 和 `FLAGS_redis_password`。通知服务使用独立的本地配置文件，按[邮件配置说明](./svc_notifyService/README.md#构建与启动)设置发件账户、SMTP 地址和授权码。

### 启动后端

先确认 Etcd、MySQL、Redis 和 FastDFS 可达。以下示例沿用上述地址，每条 `./` 开头的命令会占用一个终端，请分别启动。网关使用[快速开始](#快速开始)中的命令，已运行时无需重复启动。

```bash
# 通知与 Excel 解析
./build/release/svc_notifyService/notifyService --flagfile=svc_notifyService/mail.local.conf

./build/release/svc_excelParserService/excelParserService

# 数据库、用户与文件
./build/release/svc_dbService/dbService --fromenv=mysql_password

./build/release/svc_userService/userService --fromenv=mysql_password,redis_password

./build/release/svc_fileService/fileService --fromenv=mysql_password,redis_password

# AI 服务。将 Ollama 地址改为 AI 进程实际可访问的模型端点。
./build/release/svc_aiService/aiService --fromenv=mysql_password,redis_password \
    --chat_db="$PWD/aiChat.db" --ollama_endpoint=http://127.0.0.1:11434 --ollama_model=qwen2.5:7b
```

ChatSDK 将对话和消息写入 `--chat_db` 指定的 SQLite 文件。重启时应指向同一份可写文件，重建容器前应确认该路径已持久化。MySQL 保存会话归属和重连信息，Redis 缓存会话元数据，默认有效期为 3 天。

<details>
<summary>切换模型及核对请求地址</summary>

AI 服务启动时读取以下配置。在线模型缺少对应密钥时会跳过注册。只使用在线模型时，给 AI 服务传入 `--ollama_model=` 禁用本地模型。

| 提供方 | 当前注册的模型名 | 配置 |
| --- | --- | --- |
| Ollama | `qwen2.5:7b` | `--ollama_endpoint`、`--ollama_model` |
| DeepSeek | `deepseek-flash` | `FLAGS_deepseek_key` |
| GPT | `gpt-6-sol` | `FLAGS_gpt_key`、可选的 `FLAGS_gpt_endpoint` |
| Qwen | `qwen3.8-flash` | `FLAGS_qwen_key` |

当前 ChatSDK 中 GPT 和 Qwen 的默认请求域名分别为 `api.hopeplay.online` 和 `maas.qianwenaiapi.com`。配置密钥前请核对服务提供方与目标地址。修改后重启 AI 服务并刷新页面，发送一条消息确认推理可用。

</details>

## 接口示例

网关路由定义在 [gatewayServiceImpl.cc](./svc_gatewayService/gatewayServiceImpl.cc)，内部 RPC 消息定义在 [proto/](./proto/)。以下是 Excel 分析涉及的主要 HTTP 请求，均使用 `POST`，每次请求都应带上非空的 `requestId` 便于排查。

| 操作 | 路径 | 关键字段或结果 |
| --- | --- | --- |
| 密码登录 | `/api/user/passwd/login` | 传入 `username` 和 `password`，得到 `result.sessionId` |
| 选择模型 | `/api/ai/models` | 传入 `sessionId`，从 `result.modelList` 选取 `modelName` |
| 创建会话 | `/api/ai/session/create` | 传入 `sessionId`、`modelName`，默认场景为 `excel`，得到 `result.chatSessionId` |
| 上传工作簿 | `/api/file/upload/info` → `/api/file/upload` | 先登记元数据取得 `fileId`，再上传文件内容 |
| 绑定文件 | `/api/file/chat/map` | 传入 `sessionId`、`chatSessionId` 和 `fileId`，详见[绑定与重试](./svc_fileService/README.md#文件与会话关联) |
| 发送消息 | `/api/ai/sendStreamMessage` | 按下例发送，逐段读取 SSE |
| 恢复历史 | `/api/ai/history` | 使用 `sessionId` 和 `chatSessionId` 读取消息 |

### 流式发送

`sessionId` 标识登录会话，`chatSessionId` 标识一段对话，`fileId` 是文件服务返回的业务 ID。将下面三个占位值替换为同一账号下已绑定的实际 ID。`curl -N` 会关闭输出缓冲，便于观察每次增量。

```bash
curl -N http://127.0.0.1:9000/api/ai/sendStreamMessage \
    -H 'Content-Type: application/json' \
    --data-binary '{
        "requestId": "sales-demo-01",
        "sessionId": "<sessionId>",
        "chatSessionId": "<chatSessionId>",
        "chatType": "excel",
        "fileId": "<fileId>",
        "message": "按地区计算 2 月相对 1 月的销售额增长率，按增长率降序排列。"
    }'
```

- `plain` 用于尚未绑定文件的 Excel 会话。`excel` 要求 `fileId` 与会话绑定一致。
- `database` 用于 MySQL 和 SQLite。创建会话时传 `sessionType=database` 和 JSON 字符串 `dbConnectionInfo`，发送消息时附带 `dbType`（`MYSQL` 或 `SQLITE`）、`dbConnectId` 和逗号分隔的 `tableName`。
- 事件以空行分隔。收到 `data: [DONE]` 表示本轮已保存并结束。收到 `data: {"error":"错误描述"}` 或在完成标记前断开时，先核对历史记录和实际执行结果，避免重复执行 SQL 或发送邮件。

<details>
<summary>HTTP 状态、业务错误码与内部调用</summary>

普通 JSON 响应包含 `requestId`、`errorCode` 和 `errorMsg`。HTTP 200 仍可能携带业务错误，`errorCode=0` 表示业务成功。结构错误返回 400，登录失效返回 401（业务码 113），后端响应无效或序列化失败返回 500，节点不可用或 RPC 失败返回 503。错误码见 [errorHandler.h](./common/errorHandler.h)。

网关调用用户 RPC 的超时为 5 秒，文件、数据库和 AI 普通 RPC 为 30 秒，均关闭自动重试。流式请求鉴权后由网关通过 HTTP 发往 `/chat2Data.AiService.AIService/SendMessage`，连接、读取、写入超时分别为 10、300、30 秒。内部接口信任网关注入的用户身份，只应允许受信任的服务访问。

</details>

## 开发与测试

公共组件包括[业务错误码与异常](./common/errorHandler.cc)和[业务 ID 生成器](./common/utils.cc)。`Utils::uuid()` 生成形如 `xxxx_xxxxxxxx_yyyy` 的 18 字符标识，末尾 4 位来自进程内循环计数器。

### 代码生成

[协议定义](./proto/)变更后重新生成 Protobuf 代码，[实体定义](./data/)变更后重新生成 ODB 映射和 SQL。修改 [AI 提示词](./svc_aiService/prompt.md) 后重新构建并重启 AI 服务。

```bash
cmake --build build/release --target chat2_data_proto_codegen chat2_data_odb_codegen
cmake --build build/release --target ai_service --parallel 2
```

`proto/protoCode/`、`data/odb/` 和 `data/sql/*.sql` 是生成结果。请修改源协议、实体头文件或 `.sql.in` 模板，避免直接编辑生成文件。前端资源和本地适配记录见[前端说明](./svc_gatewayService/frontendSource.md)与[上游许可](./svc_gatewayService/frontendLicense.txt)。

### 选择测试

需要 GTest。以下示例单独构建并运行公共组件与网关用户接口测试。网关用例在回环地址启动 HTTP 和模拟 RPC 服务，无需业务数据库。

```bash
cmake -S . -B build/tests -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build/tests --parallel 2 --target \
    chat2_data_error_handler_test chat2_data_uuid_test chat2_data_gateway_user_test
(
    cd build/tests || exit 1
    ctest -R '^chat2_data_(error_handler|uuid|gateway_user)_test$' --output-on-failure
)
```

测试程序输出到各自的 [test/](./test/) 子目录。需要外部服务的集成用例请使用独立测试库。[AI 集成测试](./test/svc_aiService/)使用 `CHAT2DATA_MYSQL_PASSWORD` 和 `CHAT2DATA_REDIS_PASSWORD`，与服务启动所用的 `FLAGS_` 变量区分。

<details>
<summary>网关停止、重启与泄漏检测</summary>

[GatewayServer](./svc_gatewayService/gatewayServer.cc) 在主线程收到退出请求后先停止 HTTP，等待请求结束，再停止服务发现并回收初始化线程。再次启动时创建新的 `SvcWatcher` 和信道集合，从 Etcd 重新获取快照。单独使用脚手架时，调用方仍负责回收自己创建的线程。

```cpp
std::thread initialization([watcher] { watcher->watch(); });
// 在控制线程结束监控，不要在信号处理函数或监控回调里等待自身退出。
watcher->stop();
initialization.join();
```

[网关启停测试](./test/svc_gatewayService/gatewayServerTest.cc) 对应目标 `chat2_data_gateway_server_test`，可通过 `ETCD_TEST_ENDPOINT` 指定测试用的 Etcd。既往网关与脚手架联调中，功能断言通过后，LeakSanitizer 仍报告 gRPC 相关分配未释放。根因待确认，判断结果时请同时检查进程退出码和泄漏报告。

</details>

## 常见问题

| 现象 | 优先检查 |
| --- | --- |
| `/health` 正常，页面返回 404 | 确认 `svc_gatewayService/build/www` 指向[前端目录](./svc_gatewayService/www/)，目录中应有 `index.html` 和 `login.html` |
| 登录或分析返回 503 | 核对 Etcd 注册名、网关看到的节点地址和调用方到实际端口的连通性，尤其是容器重建后 |
| 上传 Excel 返回 212 | 先查文件服务日志中的失败 RPC，再查解析服务、数据库服务和 FastDFS 的存活节点，参见[上传排障记录](./svc_fileService/README.md#excel-上传返回-212) |
| AI 服务返回 601，MySQL 报 1054 | 用 `SHOW CREATE TABLE tbl_chatSession` 检查 `bindingOrder`，按[会话表部署说明](./svc_fileService/README.md#会话表部署)核对旧库 |
| 重启后会话存在，历史消息缺失 | 核对 `--chat_db` 指向的绝对路径、挂载目录和读写权限 |
| 邮件已受理但未送达 | 受理仅表示进入队列，检查[通知服务](./svc_notifyService/README.md)的投递日志与 SMTP 配置 |
