<p align="center">
  <img src="./chat2Data/svc_gatewayService/www/images/favicon.svg" width="72" height="72" alt="DataPilot">
</p>

<h1 align="center">DataPilot：基于 LLM 的微服务智能数据分析平台</h1>

<p align="center">
  用自然语言查询 Excel、SQLite 和 MySQL 数据，查看图表，在同一段对话里追问细节。
</p>

<p align="center">
  <a href="#分析示例">分析示例</a> ·
  <a href="#快速开始">快速开始</a> ·
  <a href="#系统架构">系统架构</a> ·
  <a href="#仓库导航">仓库导航</a> ·
  <a href="#开发与实验">开发与实验</a> ·
  <a href="./chat2Data/README.md">完整部署指南</a>
</p>

## 分析示例

> 全班平均分是多少？列出高于平均分的同学，按成绩从高到低排列，并画一张柱状图。

下载仓库中的 [学生成绩样例](./chat2ExcelEasy/test/excelParserTest/single_worksheet.xlsx)。登录 **DataPilot** 后，在「智能Excel助手」中上传工作簿，预览「学生成绩」工作表，选择模型并发送上面的问题。

这份样例共有 **6 人**，总分 **538 分**，平均分约 **89.67 分**。用下面的结果核对表格和图表。

| 排名 | 姓名 | 成绩 |
| ---: | --- | ---: |
| 1 | 王五 | 95 |
| 2 | 王二 | 92 |
| 3 | 张三 | 90 |

继续追问「全班平均分要达到 90 分，总分还差多少？」目标总分为 6 × 90 = 540 分，还差 **2 分**。

### 选择数据源

| 数据源 | 网页入口 | 适合的问题 |
| --- | --- | --- |
| Excel 工作簿 `.xlsx` | 智能Excel助手 | 哪个地区的销售额增长最快？增长额和增长率的排名一致吗？ |
| SQLite 文件 `.db` | 智能DB助手 → SQLite | 每周新增了多少订单？哪一周的退单率最高？ |
| MySQL 数据库 | 智能DB助手 → MySQL | 结合客户表和订单表，最近三个月有哪些老客户再次下单？ |

在「结果分析」中查看图表，从「历史会话」继续追问。配置邮件通知后，还可以将最近一次完整分析发送到邮箱。

## 快速开始

| 目标 | 推荐入口 | 运行方式 |
| --- | --- | --- |
| 使用完整的数据分析平台 | [DataPilot](./chat2Data/README.md) | 一个 HTTP 网关和六个后端服务，支持账号、文件、数据库、图表和历史会话 |
| 单独体验 Excel 上传 | [chat2ExcelEasy](./chat2ExcelEasy/) | 单个 HTTP 进程即可打开网页并上传工作簿，模型兼容性见下文 |
| 在 C++ 项目中接入模型 | [LLMKit](https://github.com/fw-QAQ/cpp-ai-chat-sdk) | 通过 `chat_sdk` 库接入 DeepSeek、GPT、Qwen 或 Ollama，管理流式响应和会话 |

### 启动 DataPilot

已有部署时，打开网关的 `/register.html` 或 `/login.html` 即可开始。默认网关端口为 `9000`，浏览器通过同一地址访问页面和 API。

从源码运行时，请先准备 [Linux 构建依赖](./chat2Data/README.md#1-准备依赖)。下列命令从**仓库根目录**执行，假设已将 `bite_scaffold` 的 Release 版本安装到仓库同级的 `cpp-microservice-scaffold/install-release`。若安装位置不同，调整 `CMAKE_PREFIX_PATH` 即可。

```bash
cmake -S chat2Data -B chat2Data/build/release \
    -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
    -DCMAKE_PREFIX_PATH="$PWD/../cpp-microservice-scaffold/install-release"
cmake --build chat2Data/build/release --parallel 2
```

1. 按[网关试跑说明](./chat2Data/README.md#2-构建并试跑网关)挂载 `www` 并启动网关。模块文档中的命令都从 `chat2Data/` 目录执行。
2. 准备 Etcd、MySQL、Redis 和 FastDFS。按[数据库部署说明](./chat2Data/README.md#3-构建业务服务并准备数据库)区分空库初始化和已有库升级。用户表和登录会话表的生成脚本含有删除旧表的语句。
3. 核对[服务注册地址、凭据和模型配置](./chat2Data/README.md#服务配置)，启动六个后端服务。完成登录后，用[样例工作簿](#分析示例)验证上传、查询和追问。

在网关所在环境检查 HTTP 服务和登录页面。

```bash
curl -fsS http://127.0.0.1:9000/health
curl -fsS -o /dev/null -w '%{http_code}\n' http://127.0.0.1:9000/login.html
```

健康检查响应中的 `status` 应为 `healthy`，登录页应返回 `200`。这两项只验证网关和静态资源。使用容器端口映射时，浏览器应访问宿主机地址和对外映射的端口。

<details>
<summary>单独运行 chat2ExcelEasy，检查页面和文件上传</summary>

这个版本将网页、HTTP 接口和 Excel 解析放在同一个进程中。下面的示例使用 `9080` 端口，便于和默认监听 `9000` 的微服务网关同时运行。

```bash
cmake -S chat2ExcelEasy -B chat2ExcelEasy/build/release \
    -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
    -DCMAKE_PREFIX_PATH="$PWD/../cpp-microservice-scaffold/install-release"
cmake --build chat2ExcelEasy/build/release --target chat2ExcelEasy --parallel 2
env -u DEEPSEEK_API_KEY ./chat2ExcelEasy/build/release/chat2ExcelEasy \
    --host=127.0.0.1 --port=9080
```

在同一环境访问 `http://127.0.0.1:9080/`，或在另一个终端从仓库根目录上传样例。成功响应包含 `success=true` 和 `result.fileId`。

```bash
curl -fsS 'http://127.0.0.1:9080/api/uploadFile?fileName=single_worksheet.xlsx' \
    -H 'Content-Type: application/octet-stream' \
    --data-binary @chat2ExcelEasy/test/excelParserTest/single_worksheet.xlsx
```

**模型兼容性**　[单进程服务](./chat2ExcelEasy/source/chat2ExcelServer.cc)请求 `deepseek-chat`，本仓库的 [LLMKit](./cpp-ai-chat-sdk/sdk/src/ChatSDK.cc) 注册的是 `deepseek-flash`。设置密钥后，单进程服务会因模型名不匹配而启动失败。上述命令仅对本次进程取消密钥，允许检查页面与上传功能，`/api/sendMessage` 会返回 503。需要对话分析时请使用 DataPilot。

</details>

## 系统架构

DataPilot 采用 C++17 开发，使用 Etcd 注册和发现后端节点。网关负责用户鉴权与请求转发，常规服务调用使用 brpc 和 Protobuf，流式对话通过 HTTP 和 Server-Sent Events（SSE）返回。

```mermaid
flowchart LR
    Browser["浏览器"] -->|HTTP| Gateway["API 网关"]
    Gateway --> User["用户服务"]
    Gateway --> File["文件服务"]
    Gateway --> DB["数据库服务"]
    Gateway -->|HTTP / SSE| AI["AI 服务"]
    User -->|验证码| Mail["通知服务"]
    File --> Excel["Excel 解析服务"]
    File -->|导入工作表| DB
    AI -->|查询数据| DB
    AI -->|分析结果| Mail
    AI -->|LLMKit| Model["语言模型"]
```

1. **准备数据**　文件服务把上传原件保存在 FastDFS。Excel 解析服务识别工作表和列类型，数据库服务将数据导入 MySQL。处理数据库时，用户直接选择 MySQL 或 SQLite 连接中的表。
2. **生成并执行查询**　AI 服务读取表结构和每张表最多 5 行样本，通过 LLMKit 请求模型生成 SQL。候选语句通过 [SQL 校验](./chat2Data/svc_dbService/dbDriver/sqlValidator.cc)后，由数据库服务执行。
3. **解释并保存结果**　AI 服务根据查询结果生成文字和图表配置，网关逐段转发。LLMKit 将消息保存在 SQLite 中，MySQL 记录会话归属及数据源关联，Redis 缓存会话信息。

> [!IMPORTANT]
> 使用外部模型前，请确认表结构、样本和查询结果可以发送给该服务。当前共享 Excel 连接的[表级权限检查尚不完整](./chat2Data/svc_dbService/README.md#待修复的-excel_default-共享连接表级鉴权问题)，建议在隔离环境中使用示例数据试运行。

## 仓库导航

| 目录 | 内容 | 建议从这里读起 |
| --- | --- | --- |
| [chat2Data](./chat2Data/) | DataPilot 微服务及网页 | [架构与部署](./chat2Data/README.md) · [HTTP 接口](./chat2Data/README.md#接口示例) · [RPC 协议](./chat2Data/proto/) |
| [chat2ExcelEasy](./chat2ExcelEasy/) | 单进程 Excel 应用 | [服务入口](./chat2ExcelEasy/source/main.cc) · [网页](./chat2ExcelEasy/web/) · [样例文件](./chat2ExcelEasy/test/excelParserTest/) |
| [cpp-ai-chat-sdk](./cpp-ai-chat-sdk/) | 两个应用共用的 LLMKit 组件库 | [公共接口](./cpp-ai-chat-sdk/sdk/include/ChatSDK.h) · [模型适配](./cpp-ai-chat-sdk/sdk/src/) · [调用示例](./cpp-ai-chat-sdk/examples/) |
| [example](./example/) | brpc、Etcd、FastDFS、OpenXLSX 等组件的独立示例 | [RPC](./example/rpc/) · [文件存储](./example/fastdfs/) · [Excel 解析](./example/openXLSX/) |
| [ai-model-acess-tech](./ai-model-acess-tech/) | 原始模型接入参考代码 | [参考 SDK](./ai-model-acess-tech/AIModelAcessTech/sdk/) |

## 开发与实验

两个应用通过 `add_subdirectory` 编译同仓库的 LLMKit 源码，通过 `find_package(bite_scaffold)` 加载已安装的脚手架。开发容器中的脚手架源码位于 `/home/dev/workspace/cpp-microservice-scaffold`，业务构建使用其 `install-release/` 安装目录。仓库内的同名源码目录不会随应用自动构建。修改脚手架后需要重新构建并安装 Release 版本，相关差异见 [RPC 和 FastDFS 补丁说明](./chat2Data/patches/README.md)。

- **调试服务**　[服务端口与注册名](./chat2Data/README.md#服务配置) · [流式接口](./chat2Data/README.md#流式发送) · [常见问题](./chat2Data/README.md#常见问题)
- **修改协议或实体**　[代码生成与测试](./chat2Data/README.md#开发与测试) · [测试目录](./chat2Data/test/)
- **复现中间件实验**　[脚手架实验仓库](https://github.com/fw-QAQ/study1/tree/master/cpp_microservice_scaffold_test)提供独立构建说明。涉及 Etcd、Redis、MySQL、FastDFS 或 SMTP 时，请准备相应的服务和本地配置。

### 来源与许可

[模型接入参考代码](./ai-model-acess-tech/LICENSE)、[组件示例](./example/LICENSE)和[网关前端](./chat2Data/svc_gatewayService/frontendLicense.txt)分别附有木兰宽松许可证第 2 版。前端来源与适配记录见[网关说明](./chat2Data/svc_gatewayService/frontendSource.md)，单进程版网页使用的第三方库见[依赖清单](./chat2ExcelEasy/web/vendor/README.md)。
