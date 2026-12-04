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
RPC 信道管理器仍是预留依赖，当前可不传入。

## 封装约定与协议依据

本地和容器项目规则第 3.3 节约定：用户列出的功能和接口按原设计保留；
额外辅助逻辑在一两处使用时就地表达，相同逻辑出现三个及以上真实使用位置时再考虑抽取。

- `UserData` 的数据库和缓存入口分别写明查询条件、字段映射及返回结果，移除按索引枚举分发的中间方法。
- `UserBusiness` 保留按用户 ID、昵称、邮箱命名的三个旁路缓存查询入口，各自直接表达读缓存、查 DB 和回填。
- `SessionManager` 的会话读取按缓存命中、数据库查询和缓存回填三个阶段展开，调用方继续持有原有互斥锁。
- 多字段对象使用具名变量逐字段赋值；数据库事务和错误处理按现有项目语义执行。
- 密码处理继续使用已有 `hashPassword()`、`verifyPassword()`；状态同步、登录补偿及验证码原子消费保持原有边界。

协议以 `proto/userService.proto` 为依据，包名为 `chat2Data.userService`，保留用户提供的 25 个消息和 10 个 RPC 方法。
工作区同名路径链接到业务仓库中的协议文件。协议已接入 CMake 自动生成，并由 `UserServiceImpl` 实现全部 10 个 RPC；用户服务独立进程的启动与注册仍待后续模块接入。

| 协议方法 | 当前业务对应行为 | 返回字段约定 |
| --- | --- | --- |
| `ValidNickname` / `ValidEmail` | 校验格式并检查唯一性 | RPC 层映射到错误码，无额外结果字段 |
| `UserRegister` | bcrypt 后保存用户 | 业务返回用户 ID 供内部使用，协议响应不额外增加用户字段 |
| `PasswdLogin` | 昵称优先、邮箱回退，校验密码后创建会话并置为在线 | `result.session_id` |
| `VcodeLogin` | 校验并一次性消费验证码，创建会话并置为在线 | `result.session_id` |
| `SessionLogin` | 使用已有会话找到用户并恢复在线，更新 MySQL 后删除旧缓存 | 无新会话字段，不创建新会话 |
| `GetCode` | 六位数字码、UUID 和 Redis 五分钟记录，邮件调用保留 TODO | `result.code_id` |
| `Logout` | 删除指定会话，依据剩余设备会话更新状态并删除旧缓存 | 无额外结果字段 |
| `GetUserInfo` | 使用 `session_id` 与可选目标 `user_id` 获取本人公开信息 | `result.user_info` 仅含 `user_id`、`nickname`、`email` |
| `IsSessionValid` | `UserBusiness::isSessionValid` 复用会话管理器的有效性与归属查询 | `is_valid`、`user_id` |

`request_id`、`error_code`、`error_msg` 由当前 RPC 层封装，业务层只返回业务数据。

## 验证码流程与 RPC 边界

`getVerifyCode(email)` 完成图示的四步：

1. 调用脚手架的 `biteutil::Random::code(6)` 生成六位纯数字字符串，保留前导零。
2. 用 `chat2Data::Utils::uuid()` 创建验证码记录 ID。
3. 绑定目标邮箱、Unix 秒级创建时间和未使用状态，调用 `VerifyCodeData` 写入 Redis，五分钟过期。
4. 保存成功后返回 `codeId`。此阶段只校验邮箱格式，生成过程不依赖 MySQL 查询。

`verifyCodeLogin(email, verifyCode, codeId)` 校验邮箱绑定、六位数字正文及五分钟有效期，
查询已注册用户，再调用数据层的原子消费接口。只有首次成功标记已使用的请求能够创建会话，
其余并发请求和重复请求会收到 `USER_VERIFY_CODE_INVALID`。
验证码不匹配或用户不存在时保持未使用；消费后若会话后端操作失败，需要重新获取验证码。
成功后复用现有会话管理及多设备在线状态维护逻辑，返回新会话 ID。

脚手架新增 `Random::code(std::size_t length)` 数字码重载，使用函数局部的随机设备、种子序列和引擎，
各次并发调用没有共享随机引擎状态。原无参 `Random::code()` 继续返回 32 位十六进制服务实例标识。
重载已分别合并到业务仓库的脚手架源码及当前构建实际使用的脚手架源码，并重新构建安装。

`getVerifyCode()` 已在保存验证码成功后、返回 `codeId` 前标注调用邮件子服务发送验证码的 TODO。
邮件投递和通知 RPC 仍待接入。原业务层测试通过直接调用业务方法、
查询真实 Redis 记录验证生成和登录逻辑，没有发送真实验证码邮件。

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
用户编写的 `findSession()` 及邮件发送 TODO 均原样保留；仅该次纯注释修改没有重跑业务测试。
核对命令为 `python3 build/verifyCommentsOnly.py`，结果位于 `build/commentsCompletionVerification.json`。

## 缓存与失败语义

- 业务层编排 Cache-Aside，数据层继续分别提供 DB、Redis 操作。
- 新建 UUID 会话仅写入 MySQL，首次读取时回填缓存，不再执行多余的缓存删除。
- 已有数据变更后删除对应缓存；读取先查询 Redis，未命中才访问 DB 并回填。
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
邮箱/正文绑定、缺失/过期/已用状态、消费后失败，以及并发生成和并发登录。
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
全部 RPC 按“ClosureGuard → 请求解析与必填校验 → 业务调用 → 响应封装 → 异常处理”展开，
完成回调在正常返回、提前返回和异常转换后均只执行一次。详细字段格式继续由业务层校验。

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
