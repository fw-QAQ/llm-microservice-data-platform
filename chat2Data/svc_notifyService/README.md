# 通知子服务

通知服务只向内部调用方提供 `NotifyService.SendVerifyCode` 和 `NotifyService.SendEmail`，不绑定网关路由。
协议复用 `proto/notifyService.proto`，字段与需求文档一致，所有自有类位于 `notifyService` 命名空间。

## 模块架构

模块从上到下分为 RPC Server、RPC 接口实现、业务逻辑、异步线程与抽象发送器四层。
`main.cc` 负责参数和日志初始化，通过构建器组装各层组件。

```mermaid
flowchart TB
    server["RPC Server 层<br/>NotifyServer / NotifyServerBuilder<br/>RPC 监听、服务注册与生命周期管理"]
    rpc["RPC 接口实现层<br/>NotifyServiceImpl<br/>SendVerifyCode / SendEmail"]
    business["业务逻辑层<br/>NotifyBusiness<br/>选择发送器、构造邮件任务并入队"]

    subgraph support["异步线程与抽象发送器层"]
        worker["EmailWorker<br/>EmailTask 队列、互斥锁、条件变量、工作线程"]
        sender["EmailSender（抽象基类）<br/>libcurl 发送流程、上传回调、公共 MIME 编码"]
        verify["VerifyCodeEmailSender<br/>验证码邮件正文"]
        normal["NormalEmailSender<br/>普通 HTML 邮件正文"]
        worker -->|"调用 sendEmail()"| sender
        sender -.->|"派生类"| verify
        sender -.->|"派生类"| normal
    end

    server -->|"分发 RPC 请求"| rpc
    rpc -->|"调用业务接口"| business
    business -->|"提交 EmailTask"| worker
    business -.->|"选择并持有发送器"| sender
```

| 层次（从上到下） | 主要类 | 职责 |
| --- | --- | --- |
| RPC Server 层 | `NotifyServer`、`NotifyServerBuilder` | 构建组件，绑定并启动 brpc 服务，注册到 Etcd 并持有续租对象，协调停服。 |
| RPC 接口实现层 | `NotifyServiceImpl` | 解析请求、调用业务接口、组织响应、转换异常并完成 RPC 回调。 |
| 业务逻辑层 | `NotifyBusiness` | 管理 CURL 全局环境与邮件工作线程，选择具体发送器并将调用方提供的邮件字段组成任务入队。 |
| 异步线程与抽象发送器层 | `EmailWorker`、`EmailTask`、`EmailSender` 及其派生类 | 队列同步与后台调度由工作线程负责；SMTP 发送流程由抽象基类封装，具体邮件正文由派生类构造。 |

一次请求的执行顺序为：RPC Server 接收请求 → `NotifyServiceImpl` 解析 → `NotifyBusiness`
构造 `EmailTask` 并入队 → RPC 返回接收结果；后台 `EmailWorker` 取出任务，通过任务持有的
`EmailSender` 指针调用发送流程，由具体派生类构造正文，再使用 libcurl 发送邮件。

## 构建与启动

在真实仓库的 `chat2Data` 目录执行：

```bash
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --target notify_service --parallel 2
```

使用 Release 构建时执行：

```bash
cmake -S . -B build/notifyRelease -DBUILD_TESTING=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build build/notifyRelease --target notify_service --parallel 2
```

Release 程序位于 `build/notifyRelease/svc_notifyService/notifyService`。

可执行文件为 `build/svc_notifyService/notifyService`。默认监听 9002，注册名称 `NotifyService`，
公布地址 `172.18.0.6:9002`，注册中心 `http://dev-etcd:2379`；注册中心须提前可用。
该地址用于当前容器内的用户服务调用通知 RPC，直接访问容器监听端口。
容器重建后地址变化或迁移部署时，应通过 `--notify_addr` 设置调用方实际可达的地址。
邮箱用户名和发件人已按当前配置更新为 `19973597644@163.com`，SMTP 地址为 `smtps://smtp.163.com:465`。
本机最新授权码保存在 `svc_notifyService/mail.local.conf`，权限为 `0600`，已加入 Git 忽略规则。
从模块目录启动时加载该文件：

```bash
./build/notifyRelease/svc_notifyService/notifyService --flagfile=svc_notifyService/mail.local.conf
```

`mail.local.conf` 需要通过 `--flagfile` 显式加载；仅运行 `./notifyService` 时授权码仍为空。
构造发送器只保存配置，不验证 SMTP 连接或认证是否可用，实际配置和投递错误在发送时由 libcurl 报告。
已经进入可执行文件目录时，可使用不依赖当前目录的绝对配置路径：

```bash
./notifyService --flagfile=/home/dev/workspace/llm-microservice-data-platform/chat2Data/svc_notifyService/mail.local.conf
```

授权码不写入源码或本文；其他环境也可使用 gflags 的环境变量读取功能：

```bash
read -rs -p 'SMTP 授权码: ' FLAGS_mail_password
export FLAGS_mail_password
./build/svc_notifyService/notifyService --fromenv=mail_password \
    --registry_addr=http://dev-etcd:2379 \
    --notify_addr=172.18.0.6:9002
unset FLAGS_mail_password
```

也可以通过 `--flagfile` 提供配置，配置文件不要纳入版本管理。可覆盖 `--mail_username`、
`--mail_from`、`--mail_url`、`--mail_password`、`--notify_port`、`--notify_service`、
`--notify_addr`、`--registry_addr`、`--mail_queue_capacity` 和项目既有日志参数。
SMTP 保留 libcurl 默认的证书及主机名验证，不自动重试。启动后禁用 brpc 内置调试服务。
启用 ASan 的程序在实际 `main.cc` 中默认设置 `usercode_in_pthread=true`，让 RPC 业务与异常处理
在 pthread 栈上接受内存检查；Release 沿用 BRPC 原有执行模式。

## 实现与调用语义

- `EmailSender` 为抽象基类，用每次发送独占的 CURL 句柄和收件人链表执行 SMTP 上传。
  构造函数直接保存管理者配置，不逐项检查用户名、授权码、服务器地址或发件人邮箱；
  创建发送器时发生的实际分配、构造异常由 `NotifyBusiness` 转换为“通知服务参数无效”。
  `VerifyCodeEmailSender` 构造含验证码与五分钟失效说明的 HTML，`NormalEmailSender` 保留调用方 HTML。
  中文主题使用 MIME encoded-word 并按 UTF-8 边界折行，HTML 使用 Base64 传输编码。
- `EmailTask` 保存收件人、主题、内容和发送器共享指针。`EmailWorker` 在互斥锁保护下接收 FIFO 任务，
  在锁外发送。默认最多等待 1024 个任务，不包含正在发送的任务；容量可配置。
  `_mutex` 保护运行状态和任务队列；启动、停止和析构由主线程顺序执行，其他线程可并发提交任务。
  停止时先在队列锁内禁止新任务，再释放队列锁并等待线程退出，让工作线程能取得队列锁并发送完剩余任务。
- `NotifyBusiness` 负责全局 CURL 环境、两类发送器和队列，`start()` 后才能提交任务。
  多个业务实例共享进程级 CURL 环境；首次构造须在启动服务线程之前，进程退出时清理全局环境。
  业务析构先排空本实例任务。单封邮件发送失败或抛出异常时继续后续任务，不输出正文或授权码。
- `NotifyServiceImpl` 解析协议、原样回显 `request_id`，用 `ClosureGuard` 完成回调并转换异常。
  成功码为 0，`error_msg` 为空；**成功表示任务入队，不代表 SMTP 已投递或用户已收信**。
  实际 SMTP 失败记录后台日志，现有协议不提供投递结果查询。
- `NotifyServer` 与 `NotifyServerBuilder` 放在同一组 `notifyServer.h/.cc`。
  构建器初始化邮件业务并启动工作线程，再用 `new` 创建接口并立即交给脚手架 RPC 工厂绑定和监听，最后注册。
  服务器持有注册续租对象。
  `RegisterCenterConfig` 由管理者配置，构建器原样传给 `SvcProvider`，不校验其字段或解析对外端口。
  brpc 拥有 RPC 接口，接口成员使用共享服务器控制块的别名智能指针，不单独删除接口。
  工厂在绑定前用临时智能指针保护接口，绑定或监听失败都负责回收，调用方不能再次 delete。
  Proto 和 CURL 固定回调签名中的指针仍为借用参数。
  生命周期由主线程管理，业务对象由接口持有，服务器不重复持有业务对象或提供单独的 `stop()`。
  `main()` 参考网关使用 `std::signal` 捕获 Ctrl+C/SIGTERM，处理函数只写入 `sig_atomic_t` 退出标记；
  主线程每 100 毫秒检查退出标记和 `isRunning()`，收到信号时正常退出，监听意外结束时返回失败。
  `start()` 只确认监听状态并立即返回，不调用 `RunUntilAskedToQuit()`，避免 BRPC 改写信号处理函数。
  主函数退出作用域时，服务器先停止 RPC 并等待在途请求，再由 brpc 销毁接口；
  业务析构排空邮件并回收线程，最后释放注册续租。
  租约按脚手架原有三秒期限过期。构建器重复 `build()` 返回同一实例，停止后的服务器不能重启。

Excel 与通知服务共用原有 `biterpc::RpcServerFactory::create(int, Service*)`，没有新增重载。
通用的关闭内置服务和线程配置在工厂中统一设置。脚手架源码当前位于独立的非 Git 目录，
可复现补丁保存在 `chat2Data/patches/rpcServerFactory.patch`，部署说明见该目录 README。

连接超时为 15 秒，单封总超时为 30 秒。排空全部已接收任务可能较久，受任务数量和 SMTP 响应时间影响。
队列保存在内存中，优雅停服会排空，进程被强制结束时不保证恢复任务。

## 邮件字段与错误码

收件人、验证码、邮件主题和 HTML 正文由上游业务在生成验证码或组织邮件时保证符合业务约定。
`NotifyBusiness` 的两个发送方法直接构造任务入队，不重复检查这些字段的格式、长度或内容，
也不负责查询缓存或校验验证码。RPC 层同样原样转交邮件字段。
用户邮箱格式在用户子服务的 `UserBusiness` 业务入口校验；`UserServer` 负责搭建和管理服务。
发件人账号由管理者配置，通知服务不重复校验邮箱或 SMTP 配置字段；组件创建失败及队列运行状态仍处理异常。

| 错误码 | 含义 |
| --- | --- |
| 500 | 发送器创建失败、组件依赖或队列容量无效 |
| 501 | CURL 全局环境初始化失败 |
| 502 | 后台 SMTP 投递失败（日志） |
| 503 | 工作线程未启动或已停止接收 |
| 504 | 等待队列已满，本次任务未接收 |
| 505 | RPC 边界的未分类业务异常 |

## 验证

```bash
cmake --build build --target chat2_data_notify_emailSender_test \
    chat2_data_notify_emailWorker_test chat2_data_notify_notifyBusiness_test \
    chat2_data_notify_rpcImpl_test chat2_data_notify_rpcServer_test \
    chat2_data_error_handler_test --parallel 2
ctest --test-dir build -R 'chat2_data_(notify_.*|error_handler_test)$' --output-on-failure
```

测试覆盖真实 libcurl 对本机 SMTP 的发送及拒收、中文 MIME、模板、HTML 字节保留、连接失败、
上游邮件字段原样转交、FIFO、队列容量、多线程入队期间由主线程停止、任务排空、失败隔离、RPC 字段与错误映射，
以及真实 brpc/Etcd 的注册和两类邮件投递。SMTP 测试使用本机接收器，不会发送真实外部邮件。
Etcd 集成测试默认连接 `http://dev-etcd:2379`，可设置 `ETCD_TEST_ENDPOINT`。
测试可执行文件在各自测试源码目录，构建中间文件在 `build`，二进制已加入 Git 忽略规则。

## 与已有用户服务衔接

`UserBusiness::getVerifyCode()` 已接入 `NotifyService.SendVerifyCode`：先将验证码写入 Redis，
再把同一邮箱、验证码和记录 ID 交给通知服务。通知服务确认入队后，用户服务才返回 `codeId`。
用户服务默认监控和调用的名称均为 `NotifyService`；如需改名，两侧使用相同的 `--notify_service`。
用户服务同步等待的是任务接收结果，实际 SMTP 投递仍由通知服务的后台线程完成。
