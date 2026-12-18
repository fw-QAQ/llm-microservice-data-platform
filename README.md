<p align="center">
  <img src="./chat2Data/svc_gatewayService/www/images/favicon.svg" width="72" height="72" alt="DataPilot">
</p>

<h1 align="center">DataPilot</h1>

<p align="center">
  用中文提问，分析 Excel、MySQL 和 SQLite 中的数据。
</p>

<p align="center">
  <a href="#你可以用它做什么">主要功能</a> ·
  <a href="#分析示例">分析示例</a> ·
  <a href="#快速开始">快速开始</a> ·
  <a href="#系统架构">系统架构</a> ·
  <a href="#仓库导航">仓库导航</a>
</p>

## 为什么做 DataPilot

做销售月报时，你用 Excel 算出华南的销售额环比增长最快。会上，同事顺着这个结论追问了一句。

> 如果按增长金额排名，华南还是第一吗？

回头看原始数据，华南的销售额从 8,000 元涨到 10,400 元，增长了 30%。华东从 12,000 元涨到 14,400 元，增长了 20%。**华南增长得更快，但两个地区的销售额都增加了 2,400 元。**

数据分析里常有这样的追问。换个比较方式，可能就得改公式、调整透视表。如果数据在数据库里，还得重新写 SQL。

我们做 DataPilot，就是想让你把时间花在分析问题上。上传报表或连接数据库后，你可以直接问「哪个地区增长最快」，看完结果再问「按增长金额排呢」。DataPilot 会根据你的问题生成并执行查询，把结果展示在同一段对话里。

## 你可以用它做什么

| 你的数据在哪里 | 如何开始 | 可以这样问 |
| --- | --- | --- |
| Excel 工作簿 | 在「智能Excel助手」上传 `.xlsx`，预览工作表 | 把各地区这两个月的销售额画在一张柱状图上。 |
| MySQL 数据库 | 在「智能DB助手」填写连接信息，选择要分析的表 | 上个月下过单的客户里，有多少人这个月又买了一次？ |
| SQLite 文件 | 在「智能DB助手」上传 `.db`，连接后选择表 | 最近八周，每周有多少笔订单？哪一周的退款率最高？ |

除了阅读文字解答，你还可以在「结果分析」里查看图表。下次登录时，从「历史会话」打开上次的对话，就能继续追问。

配置好邮件服务后，试着说一句「把刚才的分析发到我的邮箱」。DataPilot 会把最近一次完整分析发到你的注册邮箱。

## 分析示例

第一次使用，可以先下载仓库里的[学生成绩表](./chat2ExcelEasy/test/excelParserTest/single_worksheet.xlsx)。表里只有六名同学，方便你对照原始数据核算结果。

登录 DataPilot，在「智能Excel助手」上传这个文件。在「学生成绩」工作表中找到「姓名」和「成绩」两列，选好模型后就可以提问了。

> 全班平均分是多少？哪些同学高于平均分？请按成绩从高到低排列，画一张柱状图。

六名同学的总分是 538 分，平均分约为 **89.67 分**。图中应该有三名同学。

| 姓名 | 成绩 |
| --- | ---: |
| 王五 | 95 |
| 王二 | 92 |
| 张三 | 90 |

接着，在同一段对话里追问。

> 如果想把全班平均分提高到 90 分，总分还差多少？

全班六个人的目标总分是 6 × 90 = 540 分。扣掉已有的 538 分，还差 **2 分**。

如果想试试开头的销售问题，[这里有一份可以复制到 Excel 的销售明细](./chat2Data/README.md#分析示例)。

## 快速开始

如果团队**已经部署了 DataPilot**，打开网关的 `/register.html` 注册，或从 `/login.html` 登录。比如网关在本机的 9000 端口运行，登录地址就是 `http://127.0.0.1:9000/login.html`。

如果你准备**自己部署**，请从 [Linux 环境与构建依赖](./chat2Data/README.md#1-准备依赖) 开始。完整平台包含一个网关和六个后端服务，运行时需要 Etcd、MySQL、Redis、FastDFS 和至少一个可用的模型。你可以通过 Ollama 在本地运行模型，也可以接入 DeepSeek、GPT 或 Qwen。

> [!IMPORTANT]
> 建议先在隔离环境中用样例数据试运行。使用外部模型时，表结构、样本和查询结果会随分析请求发送给模型服务。
> 数据库连接信息可能包含密码，会保存在 MySQL 和 Redis 中。共享 Excel 连接的[表级权限检查尚不完整](./chat2Data/svc_dbService/README.md#待修复的-excel_default-共享连接表级鉴权问题)，请避免让互不信任的用户共用实例。

### 从源码构建

在仓库根目录执行以下命令。示例假设已将 `bite_scaffold` 安装到仓库同级的 `cpp-microservice-scaffold/install-release`。如果安装在其他位置，请调整 `CMAKE_PREFIX_PATH`。

```bash
cmake -S chat2Data -B chat2Data/build/release \
    -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
    -DCMAKE_PREFIX_PATH="$PWD/../cpp-microservice-scaffold/install-release"
cmake --build chat2Data/build/release --parallel 2
```

### 启动并验证

构建完成后，进入 `chat2Data/` 目录，按[部署指南](./chat2Data/README.md#快速开始)依次操作。

1. **启动网关**，确认能打开登录页。此时可以检查网页和 HTTP 服务，登录和分析功能还需要后端服务。
2. **准备业务数据库**。按[建表说明](./chat2Data/README.md#3-构建业务服务并准备数据库)区分空库初始化和已有库升级。用户表和会话表的初始化脚本含有删表语句，**请勿在已有数据的库上重复执行**。
3. **启动六个后端服务**。核对[服务地址、连接凭据和模型配置](./chat2Data/README.md#服务配置)，再登录网页，用[学生成绩表](#分析示例)验证文件上传、查询和追问。

<details>
<summary>如何单独检查网关和登录页？</summary>

在网关所在的机器上执行以下命令。如果修改了监听端口，请把 `9000` 换成实际端口。

```bash
curl -fsS http://127.0.0.1:9000/health
curl -fsS -o /dev/null -w '%{http_code}\n' http://127.0.0.1:9000/login.html
```

健康检查应返回 `"status":"healthy"`，登录页应返回 `200`。如果使用容器端口映射，请在浏览器中使用宿主机地址和映射后的端口。

</details>

<details>
<summary>只想试试 Excel 上传，可以少启动几个服务吗？</summary>

可以单独运行 [chat2ExcelEasy](./chat2ExcelEasy/)。它把网页、HTTP 接口和 Excel 解析放在一个进程中，适合检查文件上传。

目前[单进程应用](./chat2ExcelEasy/source/chat2ExcelServer.cc)使用的模型名是 `deepseek-chat`，而仓库里的 [LLMKit](./cpp-ai-chat-sdk/sdk/src/ChatSDK.cc) 注册的是 `deepseek-flash`。配置密钥后，模型名不匹配会导致启动失败。下面的命令只为本次进程取消密钥，此时可以打开网页、上传文件，聊天接口会返回 `503`。要体验完整对话，请使用上面的 DataPilot。

下面的命令同样从仓库根目录运行。

```bash
cmake -S chat2ExcelEasy -B chat2ExcelEasy/build/release \
    -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
    -DCMAKE_PREFIX_PATH="$PWD/../cpp-microservice-scaffold/install-release"
cmake --build chat2ExcelEasy/build/release --target chat2ExcelEasy --parallel 2
env -u DEEPSEEK_API_KEY ./chat2ExcelEasy/build/release/chat2ExcelEasy \
    --host=127.0.0.1 --port=9080
```

浏览器打开 `http://127.0.0.1:9080/`，或另开一个终端，从仓库根目录上传样例文件。成功响应中会包含 `success=true` 和 `result.fileId`。

```bash
curl -fsS 'http://127.0.0.1:9080/api/uploadFile?fileName=single_worksheet.xlsx' \
    -H 'Content-Type: application/octet-stream' \
    --data-binary @chat2ExcelEasy/test/excelParserTest/single_worksheet.xlsx
```

</details>

## 系统架构

以刚才的成绩表为例，如果模型只看到了 5 行样本，怎么能算出 6 个人的平均分？关键在于**模型负责生成查询，数据库负责计算**。

1. **把工作表变成可查询的表。** 文件服务将原件存入 FastDFS，Excel 解析服务识别表头和列类型，数据库服务把数据导入 MySQL。如果数据已经在 MySQL 或 SQLite 中，就直接使用你选中的表。
2. **根据问题查询数据。** AI 服务读取表结构和每张表最多 5 行样本，交给模型生成 SQL。服务会[校验 SQL](./chat2Data/svc_dbService/dbDriver/sqlValidator.cc)，检查引用的表，再交给数据库执行。样本帮助模型理解每一列的含义。计算全班平均分时，数据库会读取全部六名同学的成绩。
3. **把结果送回网页。** 模型根据查询结果生成解释和图表配置，网关把回答逐段发给浏览器。LLMKit 将消息保存在 SQLite 中，MySQL 记录会话归属及关联的数据源，Redis 缓存会话信息。

```mermaid
flowchart LR
    Browser["浏览器"] -->|HTTP| Gateway["API 网关"]
    Gateway -->|登录鉴权| User["用户服务"]
    Gateway -->|上传文件| File["文件服务"]
    Gateway -->|连接数据库| DB["数据库服务"]
    Gateway -->|提问与追问| AI["AI 服务"]
    File -->|解析工作簿| Excel["Excel 解析服务"]
    File -->|导入工作表| DB
    AI -->|执行 SQL| DB
    AI -->|LLMKit| Model["语言模型"]
    User -->|发送验证码| Mail["通知服务"]
    AI -->|发送分析结果| Mail
```

后端使用 C++17 开发，通过 Etcd 注册和发现服务。常规服务调用使用 brpc 和 Protobuf，网关通过 HTTP 和 Server-Sent Events（SSE）向浏览器[逐段返回分析结果](./chat2Data/README.md#流式发送)。

## 仓库导航

| 想了解什么 | 从哪里开始 |
| --- | --- |
| 部署、调试 DataPilot | [chat2Data](./chat2Data/) · [HTTP 接口](./chat2Data/README.md#接口示例) · [常见问题](./chat2Data/README.md#常见问题) |
| 跟踪一次分析请求 | [网关路由](./chat2Data/svc_gatewayService/gatewayServiceImpl.cc) · [AI 消息处理](./chat2Data/svc_aiService/aimessageHandler.cc) · [数据库执行](./chat2Data/svc_dbService/dbBusiness.cc) |
| 在 C++ 项目里接入模型 | [LLMKit 组件库](./cpp-ai-chat-sdk/) · [ChatSDK 接口](./cpp-ai-chat-sdk/sdk/include/ChatSDK.h) · [模型适配](./cpp-ai-chat-sdk/sdk/src/) · [调用示例](./cpp-ai-chat-sdk/examples/) |
| 单独运行 Excel 应用 | [chat2ExcelEasy](./chat2ExcelEasy/) · [服务入口](./chat2ExcelEasy/source/main.cc) · [网页](./chat2ExcelEasy/web/) |
| 修改协议和运行测试 | [RPC 协议](./chat2Data/proto/) · [代码生成与测试](./chat2Data/README.md#开发与测试) · [测试目录](./chat2Data/test/) |
| 学习各组件的用法 | [独立示例](./example/) · [RPC](./example/rpc/) · [FastDFS](./example/fastdfs/) · [Excel 解析](./example/openXLSX/) |

两个应用都通过 CMake 的 `add_subdirectory` 编译本仓库中的 LLMKit。单独使用模型组件时，也可以查看 [LLMKit 独立仓库](https://github.com/fw-QAQ/cpp-ai-chat-sdk)。微服务脚手架由 `find_package(bite_scaffold)` 加载，修改脚手架后需要重新构建并安装。相关说明见 [RPC 和 FastDFS 补丁](./chat2Data/patches/README.md)及[脚手架实验仓库](https://github.com/fw-QAQ/study1/tree/master/cpp_microservice_scaffold_test)。

### 来源与许可

[组件示例](./example/LICENSE)和[网关前端](./chat2Data/svc_gatewayService/frontendLicense.txt)分别附有木兰宽松许可证第 2 版。前端来源与适配记录见[网关说明](./chat2Data/svc_gatewayService/frontendSource.md)，单进程版网页使用的第三方库见[依赖清单](./chat2ExcelEasy/web/vendor/README.md)。
