# 用户业务与 RPC 服务层

当前业务源码在 `/home/dev/workspace/llm-microservice-data-platform/chat2Data` 维护。
工作区 `chat2DataProj/chat2data-tech/chat2Data` 的对应目录通过符号链接访问这些源码。

## 当前实现

- `SessionManager`：生成会话、检测有效性、删除会话、通过会话查询用户 ID。
  构造时注入 `SessionData` 和 `UserData`；会话与用户均存在，且用户状态为 `ONLINE` 才视为有效。
  会话/用户缺失或用户离线返回 `false`，缓存格式或后端故障仍抛出项目异常。
- `UserBusiness`：昵称/邮箱唯一性检查、注册、昵称或邮箱密码登录、验证码生成和验证码登录、会话登录、退出、个人信息查询。
- `userBusiness.cc` 匿名命名空间中的 `hashPassword()`、`verifyPassword()`：bcrypt `$2b$`、cost=12；线程独立的梅森旋转引擎由 `random_device` 播种生成 16 字节盐。
  哈希使用 libxcrypt 的可重入接口，比较使用 OpenSSL 常量时间比较接口。拒绝空密码、NUL 和超过 72 字节的输入。
- `UserData::saveUser` 按业务用户 ID 保存：已存在则更新昵称、邮箱、密码结果和状态，不存在则插入。
  更新保留数据库自增主键，其他用户的昵称或邮箱冲突仍报错；Redis 缓存继续由业务层单独处理。
- 用户状态同步复用 `saveUser(user, true)`，按 DB 中剩余会话重新计算并使用 MySQL 用户行锁串行化；
  只更新已有用户状态，保留当前数据库资料，退出某一设备不影响其他设备。不再提供独立状态刷新数据接口。
- 对外返回 `PublicUserInfo`，仅含用户 ID、昵称和邮箱；指定目标用户时必须与会话所属用户一致。

`UserBusiness` 构造时注入所有依赖。会话管理器和用户数据层不能为空；
验证码数据层在调用获取验证码、验证码登录时必须提供；仅使用其他业务时可以不传。
获取验证码时还必须注入通知 RPC 信道管理器；通知服务名通过构造函数传入，默认 `NotifyService`。

## 封装约定与协议依据

本地和容器项目规则第 3.3 节约定：用户列出的功能和接口按原设计保留；
额外辅助逻辑在一两处使用时就地表达，相同逻辑出现三个及以上真实使用位置时再考虑抽取。

- `UserData` 的数据库和缓存入口分别写明查询条件、字段映射及返回结果，移除按索引枚举分发的中间方法。
- `UserBusiness` 保留按用户 ID、昵称、邮箱命名的三个旁路缓存查询入口，各自直接表达读缓存、查 DB 和回填。
- `SessionManager` 的会话读取按缓存命中、数据库查询和缓存回填三个阶段展开，调用方继续持有原有互斥锁。
- 多字段对象使用具名变量逐字段赋值；数据库事务和错误处理按现有项目语义执行。
- 密码处理继续使用已有 `hashPassword()`、`verifyPassword()`；状态同步、登录补偿及验证码原子消费保持原有边界。

协议以 `proto/userService.proto` 为依据，包名为 `chat2Data.userService`，保留用户提供的 25 个消息和 10 个 RPC 方法。
工作区同名路径链接到业务仓库中的协议文件。协议已接入 CMake 自动生成，
由 `UserServiceImpl` 实现全部 10 个 RPC，并由 `UserServer` 启动独立服务进程。

| 协议方法 | 当前业务对应行为 | 返回字段约定 |
| --- | --- | --- |
| `ValidNickname` / `ValidEmail` | 校验格式并检查唯一性 | RPC 层映射到错误码，无额外结果字段 |
| `UserRegister` | bcrypt 后保存用户 | 业务返回用户 ID 供内部使用，协议响应不额外增加用户字段 |
| `PasswdLogin` | 昵称优先、邮箱回退，校验密码后创建会话并置为在线 | `result.session_id` |
| `VcodeLogin` | 校验并一次性消费验证码，创建会话并置为在线 | `result.session_id` |
| `SessionLogin` | 使用已有会话找到用户并恢复在线，更新 MySQL 后删除旧缓存 | 无新会话字段，不创建新会话 |
| `GetCode` | 六位数字码、UUID 和 Redis 五分钟记录，调用通知服务接收验证码邮件任务 | `result.code_id` |
| `Logout` | 删除指定会话，依据剩余设备会话更新状态并删除旧缓存 | 无额外结果字段 |
| `GetUserInfo` | 使用 `session_id` 与可选目标 `user_id` 获取本人公开信息 | `result.user_info` 仅含 `user_id`、`nickname`、`email` |
| `IsSessionValid` | `UserBusiness::isSessionValid` 复用会话管理器的有效性与归属查询 | `is_valid`、`user_id` |

`request_id`、`error_code`、`error_msg` 由当前 RPC 层封装，业务层只返回业务数据。

## 验证码流程与 RPC 边界

`getVerifyCode(email)` 按以下顺序执行：

1. 校验邮箱和依赖，通过 `SvcChannels::getNode()` 获取配置的通知服务信道；无节点时报告业务失败。
2. 用 `chat2Data::Utils::uuid()` 创建记录 ID，调用 `biteutil::Random::code(6)` 生成保留前导零的数字码。
3. 绑定目标邮箱和 Unix 秒级创建时间，调用 `VerifyCodeData` 写入 Redis，五分钟过期。
4. 调用 `NotifyService.SendVerifyCode`，邮箱与数字码直接使用缓存记录的值，`request_id` 使用记录 ID。
5. 通知服务确认接收任务后返回 `codeId`。生成过程不依赖 MySQL 查询，也不等待后台 SMTP 投递。

通知 RPC 的单次超时为 2 秒，禁用自动重试以免重复发信。传输失败报告 `USER_BUSINESS_ERROR`，
通知服务的业务错误保留原错误码；失败响应不返回 `codeId`，已写入的验证码记录仍按原有五分钟 TTL 过期。
`--notify_service` 同时用于监控服务名和业务调用，默认值与通知服务的 `NotifyService` 一致。

`verifyCodeLogin(email, verifyCode, codeId)` 校验邮箱绑定、六位数字正文及五分钟有效期，
查询已注册用户，再调用数据层的 `deleteVerifyCode()`，通过 Redis++ 的 `del()` 原子删除缓存。
只有实际删除成功的请求能够创建会话，其余并发请求和重复请求会收到 `USER_VERIFY_CODE_INVALID`。
验证码不匹配或用户不存在时保留原缓存；删除后若会话后端操作失败，不恢复缓存，需要重新获取验证码。

验证码记录只保存 `codeId`、`code`、`email`、`createdAt` 四个 JSON 字段，业务结构和缓存均不再保存
`used`。删除接口不解析缓存内容，因此也能清理格式损坏或值类型错误的验证码键。
是否允许登录仍由业务层先校验；并发请求依靠 `del()` 的返回数量判断哪个请求成功消费。
获取验证码始终生成新的 UUID，不复用已消费的 ID；数据层只拒绝覆盖仍存在的键。
成功后复用现有会话管理及多设备在线状态维护逻辑，返回新会话 ID。

脚手架新增 `Random::code(std::size_t length)` 数字码重载，使用函数局部的随机设备、种子序列和引擎，
各次并发调用没有共享随机引擎状态。原无参 `Random::code()` 继续返回 32 位十六进制服务实例标识。
重载已分别合并到业务仓库的脚手架源码及当前构建实际使用的脚手架源码，并重新构建安装。

验证码测试使用本机通知 RPC 接收器，并对照真实 Redis 记录检查邮箱、数字码和关联 ID；
覆盖正常接收、通知节点缺失、队列拒绝、传输失败和并发生成，不连接真实 SMTP 邮箱。

## 注释约定

函数的功能、参数、返回值说明集中放在 `.h` 的声明处，`.cc` 保留复杂逻辑和具体接口调用的说明。
匿名命名空间中的内部函数无需单独新增头文件。
业务关键流程参考用户编写的 `findSession()`，使用 `//1.步骤说明`、`//2.步骤说明` 编号注释。
不常用的调用说明包括随机源/种子、`crypt_rn`、`OPENSSL_cleanse`、
`CRYPTO_memcmp`、UTF-8 转换的消费字节数，以及时间戳单位换算。
本地学习仓库和远程工作区的 `CHAT2DATA_RULES.md` 第 4.3 节已明确注释完整性要求，
现有代码维护与后续开发均需同步补全相关说明，包括参数边界、分支原因、异常语义、缓存/事务/并发及不常用接口约定。
此前注释补齐阶段对用户业务、会话管理、三类数据访问、公共错误/UUID 工具及网关关键流程补充说明，未改动逻辑。
该阶段已比较 16 个修改后的 C++ 源/头文件与对应备份，非注释代码 token 完全一致；
用户编写的 `findSession()` 原样保留；仅该次纯注释修改没有重跑业务测试。
核对命令为 `python3 build/verifyCommentsOnly.py`，结果位于 `build/commentsCompletionVerification.json`。

## 缓存与失败语义

- 业务层编排 Cache-Aside，数据层继续分别提供 DB、Redis 操作。
- 新建 UUID 会话仅写入 MySQL，首次读取时回填缓存，不再执行多余的缓存删除。
- 已有数据变更后删除对应缓存；读取先查询 Redis，未命中才访问 DB 并回填。
- 注册与登录分开：新账号以 OFFLINE 状态写入 MySQL，随后立即回填 ID、昵称、邮箱三个用户缓存入口，
  固定一小时过期，不创建登录会话。缓存回填失败时数据库记录已经提交，异常继续向上传播。
- 会话有效性检查同时读取所属用户的旁路缓存；用户状态变化后，现有业务流程会删除用户缓存。
  `isSessionValid()` 仍要求用户为 ONLINE；会话登录入口负责依据现存会话恢复 ONLINE，允许初始为 OFFLINE。
  会话登录完成后 MySQL 状态更新、三个旧用户缓存删除，重复调用不会生成额外会话。
- 用户缓存包括 ID、昵称、邮箱三个 Hash，TTL 为 1 小时；会话 Hash 的 TTL 为 3 天。
  命中缓存不续期，JSON 编解码复用 `bitejson`，当前封装位于脚手架的 `json_util.h`。
- **3 天是缓存 TTL，不是登录会话的绝对有效期。** 现有会话表不含创建/过期时间，
  缓存到期后仍可从 DB 回填；绝对登录有效期需要后续另行确定并扩展持久化模型。
- 会话管理器的互斥锁防止同一管理器并发读取回填与退出相互覆盖；
  此锁不跨进程，不提供分布式缓存读删的线性一致性保证。
- MySQL 与 Redis 之间没有分布式事务。DB 提交后缓存删除失败会报告
  `USER_CACHE_INVALIDATION_ERROR`，不能理解为 DB 写入已回滚。
  登录的后续步骤失败时尽力撤销新会话；补偿失败会记录日志。
- `logout` 可重复调用，单次退出只有在 DB 删除、缓存删除和用户状态刷新完成后才返回成功。
  后端故障时按实际阶段报告异常，跨系统操作可能部分完成。

## 构建与测试

依赖容器已有的 C++17、ODB、bite_scaffold、libxcrypt、OpenSSL、gtest。
从模块根目录执行：

```sh
cmake -S . -B build
cmake --build build -j 4
ctest --test-dir build --output-on-failure \
  -R '^chat2_data_(user_data|session_data|verify_code_data|error_handler|session_manager|user_business|user_rpc)_test$'
```

数据集成测试复用 `testSupport`，需要通过 `CHAT2DATA_MYSQL_*`、`CHAT2DATA_REDIS_*`
环境变量提供已有测试配置；密码不写入源码。测试只清理各用例生成的记录和键，不执行全库清理。
新增程序输出到各测试源码目录，中间文件保留在构建目录；可执行文件由各目录 `.gitignore` 排除。

密码处理已并入 `userBusiness.cc` 的匿名命名空间，密码相关测试通过注册、登录接口验证。
验证码相关用例覆盖生成记录、数字格式、Redis TTL、错误参数、依赖故障、前导零、
邮箱/正文绑定、缺失/过期/消费删除、消费后失败，以及并发生成和并发登录。
验证码生成/登录阶段的构建与验证结果记录在 `build/verifyCodeBusinessVerification.json`，
测试日志位于 `build/verifyCodeBusinessTests.log`。

验证码生成与登录阶段已通过上述 6 个测试程序的 95 个用例。
在线状态检查变更的验证结果与日志分别位于 `build/sessionOnlineStatusVerification.json`、
`build/sessionOnlineStatusTests.log`。

在线状态检查变更构建成功，上述 6 个测试程序共 100 个用例全部通过；新增 5 个相关验证用例。

本次按图片和协议对齐的构建与测试结果记录在 `build/businessFlowProtoVerification.json`，
构建和测试日志分别位于 `build/businessFlowProtoBuild.log`、`build/businessFlowProtoTests.log`。

本次按图片和协议对齐后，完整模块构建成功；相关 6 个测试程序共 101 个用例全部通过。


## 用户 RPC 服务层

`UserServiceImpl` 位于 `userService` 命名空间，继承协议生成的
`chat2Data::userService::UserService`，构造时接收外部创建的 `std::shared_ptr<UserBusiness>`。
全部 RPC 按“ClosureGuard → 请求解析 → 业务调用 → 响应封装 → 异常处理”展开，
完成回调在正常返回、提前返回和异常转换后均只执行一次。
字段合法性统一由业务入口检查，RPC 层不再重复检查空字段。
用户输入统一由 UserBusiness 入口校验，数据类和会话管理器接收已校验参数。
缓存读取信任本项目写入的固定结构，直接反序列化并赋值，不重复检查字段数量、类型、非空值和索引归属；
Redis 操作失败和 JSON 解析失败仍上报原有错误码。
注册和密码登录在业务入口统一检查原始密码，内部哈希计算、比较函数只处理已校验的输入。

- 每次调用清空旧响应并回显 `request_id`；允许空请求 ID，不改变业务字段约束。
- 缺少必填业务字段返回 `USER_INVALID_ARGUMENT`。`GetUserInfo.user_id` 可省略，传入时由业务层校验归属。
- 唯一性检查为 false 时，分别返回 `USER_NICKNAME_EXISTS`、`USER_EMAIL_EXISTS`。
- 已知业务异常沿用原错误码和 `error2String()` 描述；其他异常统一返回 `USER_BUSINESS_ERROR`（116）。
  不把原始异常正文、密码或验证码正文写入响应或 RPC 日志。
- 成功只设置 `SUCCESS`，`error_msg` 保持为空；失败响应清除 `result`、有效会话标志和用户 ID。
- `IsSessionValid` 查询完成但会话无效时返回 `SUCCESS`、`is_valid=false` 和空 `user_id`；
  后端故障仍返回非零错误码。有效时返回 `is_valid=true` 和所属用户 ID。
- 注册和会话登录响应没有结果字段；获取验证码只返回 `result.code_id`；
  密码和验证码登录返回 `result.session_id`；个人信息只有 `result.user_info` 的三个公开字段。

协议原有 25 个消息、10 个 RPC、字段名与编号保持原样。`proto/CMakeLists.txt`
支持独立构建和根项目构建，在 `proto/protoCode` 生成 `.pb.h/.pb.cc`，
这些生成文件由 `proto/.gitignore` 排除。其他模块可链接 `chat2Data::proto` 和 `chat2Data::userRpc`。

`test/svc_userService/rpcImpl/userServiceImplTest.cc` 覆盖全部方法的必填参数、Redis 异常，
以及涉及 MySQL 的九个方法的数据库异常；另验证成功路径、业务失败、字段结构、响应复用、
回调次数、Protobuf 序列化和本机临时端口上的真实 BRPC 请求。
测试沿用既有环境变量与测试记录清理机制，邮件投递不在此次验证范围内。

本次 RPC 验证：完整项目构建及 `proto` 独立构建均通过；原有六个测试程序的 103 个用例通过，
新增 RPC 测试程序的 15 个用例通过，合计 118 个用例。现有根构建启用
`-Wall -Wextra -Wpedantic -Werror`、ASan 和 UBSan。
真实 BRPC 测试从 `server.options()` 复制配置，沿用服务器持有的消息工厂，
避免当前旧版库在默认配置被覆盖时丢失工厂指针；不关闭或屏蔽内存检查。
验证结果记录在 `build/userRpcVerification.json`，构建及测试日志位于同目录 `userRpc*.log`。

## 用户 RPC 服务器与构建器

`UserServer` 只保存 `_serviceImpl`、`_server` 和 `_serviceWatcher` 三个成员。
`userServerBuilder.h/.cc` 按“信道管理 → 业务依赖 → RPC 接口 → RPC 工厂 → 服务发现 → 注册 → 服务器 → 返回”
顺序构建，直接使用 `biterpc::RpcServerFactory::create()` 返回的 `std::shared_ptr<brpc::Server>`。
`RegisterCenterConfig` 仅定义在构建器头文件中，服务器不保存端口或注册配置。

构建器分别提供 `setMysqlConfig`、`setRedisConfig`、`setPort`、`setRegisterCenterConfig`、
`setEtcdAddr` 和 `setWatchServices`。setter 只保存配置。
`build()` 直接使用管理者提供的监听端口、注册和发现地址以及监控服务名，不在构建器中校验这些配置。
MySQL、Redis 配置分别交给脚手架工厂处理，`main` 和 Builder 不再复制其检查条件。
`RegisterCenterConfig` 原样传给 `SvcProvider`，对外端口也不再解析。
私有的 `UserServer` 构造函数只接收 Builder 已构建成功的组件，不再重复检查监听状态。
`build()` 在主线程完成服务发现与注册后返回已监听的服务器。
服务发现复用 `SvcWatcher`、`SvcChannels`，回调持有信道管理器，不捕获构建器的 `this`。
注册和续租复用脚手架的 `SvcProvider`，不修改脚手架，也不另外实现租约客户端或超时流程。
Etcd 按部署约定在用户服务启动前准备好。

`UserServer::start()` 直接调用 `brpc::Server::RunUntilAskedToQuit()`，等待控制台 Ctrl+C 或 SIGTERM，
由 brpc 停止监听并等待在途请求完成。生命周期由主线程管理，不再提供 `stop()`、`isRunning()`，
也不添加生命周期互斥锁或额外的服务发现初始化线程。析构时确保 RPC 请求结束后再停止监控。

每个服务实例使用独立构建器。**构建器持有 `SvcProvider`，必须保持存活到服务退出**。
`main` 在服务器前声明构建器，退出时先析构服务器，再释放构建器中的 Provider、停止续租；
节点随脚手架当前的 3 秒租约到期自动移除。不同实例使用独立构建器和注册租约。

当前脚手架工厂内部使用 `SERVER_OWNS_SERVICE`，要求接口对象使用 `new` 创建。
构建器将接口交给工厂后，用 shared_ptr 的别名构造为 `_serviceImpl` 共享 RPC 服务器的控制块，
接口由 RPC 最终释放，避免示例中 make_shared 与工厂同时接管同一接口所造成的重复释放。
`UserServer::_server` 同样使用 shared_ptr 承接工厂结果，服务器仍只保存三个成员。

工厂采用其默认 RPC 配置，包括内置调试服务；`main` 将 MySQL/Redis 密码复制到连接配置后，
清空对应 gflags 当前值和运行时默认值，避免 `/flags` 返回密码；连接配置保留已复制的认证信息。

Builder 统一调用一次 `DBFactory::mysql()` 和一次 `RedisFactory::create()`，
`UserData(mysql, redis)`、`SessionData(mysql, redis)` 和 `VerifyCodeData(redis)` 接收共享句柄。
用户与会话共用同一个 ODB 对象及连接池，三个数据类共用同一个 Redis 客户端及连接池。
数据类不再接收连接配置或在内部创建句柄；构造时拒绝空依赖，操作时沿用原有后端错误码。
shared_ptr 保证创建方的局部引用释放后，句柄仍存活到最后一个数据对象释放它们。
`SessionManager` 和 `UserBusiness` 继续按本项目当前的依赖参数顺序构造。

MySQL、Redis 客户端沿用现有数据层的延迟连接行为；服务器启动成功表示 RPC、注册和发现已就绪，
不表示数据库认证、表结构和缓存连接均已验证。实际后端故障仍按原有业务错误码返回。
通知服务的发现信道已用于验证码邮件调用；用户服务返回成功表示缓存写入且通知任务已接收。

### 构建与启动

从 `chat2Data` 目录使用现有构建：

```bash
cmake -S . -B build
cmake --build build --target user_service -j 2
```

日常开发统一使用上面的根目录 `build`，只指定 `user_service` 目标即可，
不需要在 `svc_userService` 下另建一套 CMake 构建目录。
确需独立构建时，仍可复用根项目的 Proto、ODB 和公共代码，将中间文件放在根构建目录内：

```bash
cmake -S svc_userService -B build/userServiceStandalone -DBUILD_TESTING=OFF
cmake --build build/userServiceStandalone --target user_service -j 2
```

根构建按真实 CMake 文件位置查找相邻的 `../../cpp-microservice-scaffold/install-release`，
上述两个入口及工作区符号链接入口均可使用。脚手架安装在其他目录时，配置命令增加
`-DCMAKE_PREFIX_PATH=/实际安装前缀`，或
`-Dbite_scaffold_DIR=/实际安装前缀/lib/cmake/bite_scaffold`。

根构建输出 `build/svc_userService/userService`；独立入口输出
`build/userServiceStandalone/chat2Data/svc_userService/userService`。
首次运行前应已按既有 `data/sql` 初始化 MySQL 表，并配置实际数据库密码和 Redis 密码。
通过环境变量 `FLAGS_mysql_password`、`FLAGS_redis_password` 提供密码后，可运行：

```bash
./build/svc_userService/userService \
    --mysql_host=dev-mysql --mysql_port=3306 --mysql_user=root --mysql_database=chat2Data \
    --redis_host=dev-redis --redis_port=6379 --redis_db=0 \
    --fromenv=mysql_password,redis_password \
    --user_port=9001 --user_service=userService --user_addr=172.18.0.6:9001 \
    --registry_addr=http://dev-etcd:2379 --etcd_addr=http://dev-etcd:2379 \
    --notify_service=NotifyService --log_level=2
```

`user_addr` 默认向 Etcd 公布当前容器的 `172.18.0.6:9001`，供网关内部调用；
容器重建后地址变化或部署到其他容器、主机时，应通过 `--user_addr` 设置实际可达地址。
`user_service` 应与网关的用户服务名称一致。注册中心与发现地址分别由 `registry_addr`、`etcd_addr` 设置。
其他配置包括 `mysql_charset`，以及 `log_async`、`log_level`、`log_format`、`log_path`。
按当前 main 的精简配置，两种连接池容量和 Redis ACL 用户使用脚手架配置结构体的默认值。
端口范围为 1~65535，Redis 库索引非负，日志级别为 0~6。
主程序通过 brpc 等待 `SIGINT`/`SIGTERM`，请求结束后返回 0；构建失败返回非零。
注册续租故障沿用脚手架自身的日志处理，主程序不再轮询运行状态。

日志初始化统一由 main 完成：解析日志参数后调用一次 `bitelog_init()`，成功后才配置并构建组件。
日志参数或初始化失败时直接写 stderr 并返回失败；日志已就绪后的构建、运行错误使用 `ERR`。
用户服务和网关组件不再重复检查 `g_logger` 或调用日志初始化；测试入口负责自己的日志准备。


### 服务器验证

新增测试位于 `test/svc_userService/rpcServer/userServerTest.cc`，使用既有数据库环境变量，
Etcd 默认地址为 `http://dev-etcd:2379`，可通过 `ETCD_TEST_ENDPOINT` 指定测试集群。

```bash
cmake --build build --target chat2_data_user_server_test -j 2
ctest --test-dir build -R '^chat2_data_user_server_test$' --output-on-failure
```

ASan 构建的服务器集成测试使用 brpc 的 `usercode_in_pthread` 模式执行业务代码，
保留 ASan/UBSan 检查；当前依赖组合在默认 bthread 模式的异常路径上出现过 ASan 栈报告。
实际主程序在启用 ASan 时默认使用 `usercode_in_pthread=true`，与测试保持一致；
内存检测保持启用，未启用 ASan 的构建继续使用框架默认模式。

6 个用例覆盖配置错误、端口冲突及重试、构建器持有续租期间的真实 RPC 流程、
超过初始 TTL 后的续租、析构清理和多实例租约隔离。
每个用例使用唯一数据库记录及服务前缀，只清理自己的数据；新增测试二进制不纳入 Git。

初始化线程调整前的验证中，原有 7 组测试的 118 个用例通过，8 个服务器功能用例的断言通过。
根目录和独立入口构建成功，普通构建的独立主进程通过真实 RPC、SIGINT/SIGTERM 退出、节点注销、
内置 `/flags` 关闭及非法参数退出码验证。
现有 ASan/UBSan 构建的服务器测试仍被 LeakSanitizer 报告 brpc 线程局部存储池和 gRPC 内部对象保留，
因此服务器测试进程返回失败，不能视为内存检查通过；未修改依赖、关闭检测或增加屏蔽规则。
最终无响应注册中心用例加入后，整组报告 34,686 字节、122 次分配仍未释放，堆栈位于上述依赖中。
日志为 `build/rpcServerFinalTests.log`、`build/rpcServerFinalServerTests.log` 和 `build/rpcServerMainTests.log`，
汇总结果为 `build/rpcServerVerification.json`。

服务发现改为主线程同步初始化后，用户服务和测试目标、独立入口构建均成功，
现有 7 个服务器功能用例的断言通过；独立主进程的 RPC、信号退出和节点注销验证通过。
LSan 仍报告 brpc/gRPC 依赖内部对象保留，共 34,510 字节、120 次分配，测试进程仍返回失败。
本次记录为 `build/rpcServerSynchronousVerification.json`，构建、测试和进程日志为同目录下的
`rpcServerSynchronous*.log`。

服务器简化为三个成员后，根目录与独立入口构建成功，6 个功能用例的断言通过。
独立主进程通过真实 RPC、Ctrl+C/SIGTERM 退出、租约到期下线以及非法参数退出码验证；
SIGTERM 使用 brpc 自带的 `graceful_quit_on_sigterm` 开关，主程序不另写信号处理函数。
当前 LSan 仍报告 brpc 内部保留 440 字节、5 次分配，服务器测试进程因此返回失败。
本次记录为 `build/rpcServerBuilderOwnershipVerification.json`，对应日志为
`build/rpcServerBuilderOwnership*.log`；未修改脚手架或增加内存检查屏蔽。

接入 RPC 工厂并改为共享数据句柄后，完整项目构建与独立服务构建成功。
7 组回归测试共 119 个用例通过，包括新增的跨三个数据类共享句柄及释放顺序验证；
6 个服务器用例的功能断言通过。实际进程通过 RPC、SIGINT/SIGTERM 退出、租约到期下线、
密码 flag 清空和非法参数退出码验证。服务器测试仍因工厂/brpc 内部的 LSan 报告返回失败，
当前为 480 字节、10 次分配；未修改脚手架或屏蔽检测。
本次记录为 `build/rpcServerSharedHandlesVerification.json`，日志为 `build/rpcServerSharedHandles*.log`。

日志初始化统一到入口后，完整项目和用户服务独立构建成功，10 项进程检查通过，覆盖同步/异步日志、
日志路径无效、日志级别无效、业务参数无效、RPC、SIGINT/SIGTERM 退出以及租约到期下线。
用户服务与网关组件共 14 个用例的功能断言通过；测试进程仍因既有依赖的 LSan 报告返回失败，
分别为网关 23,268 字节、95 次分配，用户服务器 480 字节、10 次分配。
记录为 `build/mainLogInitializationVerification.json`，构建、组件测试与进程测试日志为
`build/mainLogInitialization*.log`。


## 验证码删除方式调整（2026-12-04）

`deleteVerifyCode()` 直接调用 Redis++ 的 `del()` 删除完整记录，删除数量为 1 时返回 true，
键不存在、过期或已被其他请求删除时返回 false；不读取或重写缓存来标记使用状态。
结构体及缓存 JSON 已移除 `used`。登录在邮箱、正文、有效期和用户校验通过后再删除，
只有删除成功才能创建会话；后续失败不恢复已删除的验证码。

完整项目构建通过，相关 7 个测试程序共 118 个用例通过，沿用 ASan/UBSan 检查。
验证记录位于 `build/verifyCodeDeletionVerification.json`，构建与测试日志见同目录 `verifyCodeDeletion*.log`。

## 数据库连接退出清理

正式 main 配置 DataBaseService 发现和调用。UserBusiness::logout 在登录会话仍有效时，
调用 DeleteUserAllConn 清理该用户数据库连接、SQLite 下载文件及 Excel 副本，再删除会话并同步在线状态。
清理失败继续抛出项目异常并保留会话，允许重试；不引入多端连接分组。
独立构造 UserBusiness 或 UserServerBuilder 时数据库服务名可以为空，正式 main 显式注入。
