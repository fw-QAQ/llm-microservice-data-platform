# 文件子服务

实现 `proto/fileService.proto` 中全部 11 个 RPC。原文件保存在 FastDFS，固定元数据表及
worksheet 映射使用 MySQL，缓存使用 Redis Hash。额外的状态、本地存储路径字段已取消。

`FileInfoEntity` / `WorksheetEntity` 映射两张固定表；`FileData` / `WorksheetData` 分别提供
数据库和缓存操作。`FileBusiness` 实现归属校验、旁路缓存、文件传输、解析 RPC 和失败补偿；
`FileServiceImpl` 只转换协议与附件，`FileServerBuilder` 组装依赖并启动、发现和注册服务，
`FileServer` 等待请求完成后回收组件。正式入口是本目录的 `main.cc`。

## 固定表与生成文件

从真实仓库的 `chat2Data` 目录执行：

```bash
cmake -S . -B build/fileRelease -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build/fileRelease --target chat2_data_odb_codegen --parallel 2
```

映射代码生成到 `data/odb`。业务数据库由使用者手动创建表，服务启动不执行建表 SQL。
在目标业务数据库中，先执行 `data/sql/fileInfoEntity.sql`，再执行 `data/sql/worksheetEntity.sql`。
两张新增固定表的生成脚本只包含创建语句。文件 ID 唯一，worksheet 的业务 `fileId` 外键引用
文件表的唯一业务键，带 `ON DELETE CASCADE`；另有用户索引及文件/worksheet 名称联合唯一索引。

`data/sql/worksheetForeignKey.sql.in` 是手写的 ODB 编译器输入，外键已经合并到
`worksheetEntity.sql`，不单独执行。生成代码及最终 `.sql` 不纳入 Git；该 `.sql.in` 输入需要版本管理。
工作区 `chat2data-tech/chat2Data/data` 链接到同一真实目录，可从工作区访问生成结果。

### 会话表部署

文件关联和删除共用 `tbl_chatSession`。新库或还没有这张表的库，在文件表创建完成后执行
`data/sql/chatSessionEntity.sql`。生成脚本已包含指向文件表的外键和按文件、绑定顺序建立的联合索引。

已有旧版会话表且缺少 `bindingOrder` 时，暂停关联和删除写入，在同一个业务库依次执行以下语句一次。
第一条增加序号和索引，第二条把当前文件入口对应的会话标为最近绑定。旧版没有完整的绑定顺序，
其余历史会话保留零值，可以从历史记录打开，但重试时不会覆盖文件入口。

```sql
ALTER TABLE tbl_chatSession
    ADD COLUMN bindingOrder BIGINT UNSIGNED NOT NULL DEFAULT 0 AFTER fileId,
    ADD INDEX chatSession_file_order_i (fileId, bindingOrder);

UPDATE tbl_chatSession AS c
JOIN tbl_fileInfo AS f ON f.fileId = c.fileId AND f.chatSessionId = c.chatSessionId
SET c.bindingOrder = 1
WHERE c.userId = f.userId AND c.sessionType = 'excel' AND c.bindingOrder = 0;
```

升级表结构后一起切换网关、AI 服务和文件服务，再恢复写入。旧网关只调用文件服务，无法发起新的主关联。

## 业务行为

- Excel 先 `UploadFileInfo`，再用返回的文件 ID 调用 `UploadFile`。附件必须与元数据大小一致，
  默认限制 10 MiB；文件名最多 64 个 UTF-8 字符，仅接受 `.xlsx`、`.db`，前端不带点的后缀也接受。
  名称作为单个文件名校验，原名保留，不编码、替换或截断；数据层不重复做入口校验。
- Excel 上传后更新 FastDFS ID，调用 `GetWorksheets` / `ParseExcel`，只传存储 ID。
  Excel 服务负责下载和清理自身的临时文件，文件服务不另外落盘，也不依赖共享挂载。
  表名由规范化 worksheet 名称加 UUID 构成，原始 worksheet 名称另行保存。
- SQLite 的上传协议没有元数据文件 ID，`UploadSQLiteFile` 根据附件实际大小一次生成元数据，
  上传原始二进制内容；不解析数据库、不关联聊天。`GetSQLiteFile` 返回 FastDFS ID 和原始文件名，供数据库服务直接下载。
- 普通用户接口由已经鉴权的网关注入可信 `user_id`；文件业务层核对记录归属。
  没有 `user_id` 的 `GetSQLiteFile`、`GetWorksheetDBTables` 使用用户服务的 `IsSessionValid`
  取得登录会话归属。登录 `session_id` 与聊天 `chat_session_id` 不混用。
- 已经保存上传内容的文件不能再次写入新的 FastDFS ID，失败的请求只清理本次上传的文件。
  解析失败会尝试清除本次保存的 ID 并删除上传的文件，处理失败时记录文件 ID 和 FastDFS ID。
- 删除文件时按 `tbl_chatSession.fileId` 查出所有会话，逐个调用 `AIService.DeleteSession`。
  确认清理后再调用数据库服务清理动态表或 SQLite 下载连接，接着删除 FastDFS 原文件。
  元数据采用延迟双删，先删除文件和工作表映射缓存，再删除固定表记录及级联映射，
  等待 500 毫秒后再次删除这两类缓存，请求在第二次删除完成后返回成功。
  首次缓存删除失败时不继续删除数据库；第二次缓存删除失败时报告异常，此时数据库记录已经删除。
  SDK 对远端已不存在返回删除完成，因此 FastDFS 已删、数据库删除失败的情况可重试。
  多个系统之间不提供原子事务；进程异常终止时不自动执行跨系统恢复。
- 缓存键为 `file:<fileId>`、`worksheet:<fileId>`。Hash 字段分别用 JSON 编码，固定三天 TTL。
  读缓存未命中才查 DB 并回填；保存和更新在 DB 提交后删除缓存，删除文件采用上述延迟双删，普通读取不续期。
  缓存损坏或后端故障抛项目异常；缓存清理失败时，数据库是否已经修改取决于失败发生的业务阶段。

## 文件与会话关联

一个 Excel 文件可以对应多个历史会话。历史恢复依赖 `tbl_chatSession.fileId`，
文件列表里的 `tbl_fileInfo.chatSessionId` 只用于跳转到最近绑定的会话。
因此网关收到 `POST /api/file/chat/map` 后按以下顺序执行。

1. 登录鉴权后，用可信用户 ID 调用 `FileService.GetFileInfo` 确认文件归属和类型。
2. 调用 `AIService.UpdateSessionFile`。AI 服务先锁文件行并确认上传状态，再核对会话归属和类型。
   首次绑定 Excel 时保存 `fileId` 和该文件下的绑定序号，提交后删除 `chat_session:<chatSessionId>`。
   SQLite 会话在创建时已指定文件，此处只允许确认同一个文件。
3. 仅 Excel 需要 `FileService.HandleFileChatSessionMap`。文件服务锁定同一文件行，
   从共享 MySQL 库查验主关联，只让最近的绑定更新文件入口，提交后删除 `file:<fileId>`。

两个写入分别提交，每个事务都在发起下一次 RPC 前结束。任一步失败，网关返回错误，停止后续调用。
若最后一步失败，历史会话仍能定位文件，文件列表入口可能暂时缺失或仍指向旧会话。
客户端可以用原文件 ID、会话 ID 重提请求。服务会重新清理缓存，已绑定的会话保留原序号。
例如 A 先绑定，B 后绑定，即使 A 的文件更新最后送达，也不会把入口从 B 改回 A。
当前没有后台自动补偿。删除聊天会话时，仅当文件入口仍指向该会话才清空入口。

## 数据库服务依赖

数据库依赖已接入，上传在解析后调用 ImportExcelData 建表导入，全部成功才提交映射。
失败尝试删除本次表；清理 RPC 失败时保留映射和原文件供再次删除定位。
PreviewExcel 先检查文件归属，再按映射调用 GetTableData 返回原始工作表的分页数据。
SQLite 删除通过现有 DisconnectDatabase 的可选业务 file_id 请求后端回收本地文件，网页不传本地路径。

数据库服务注册名默认 `DataBaseService`，可用 `--db_service` 覆盖。

## Excel 上传返回 212

### 现场现象

2026-12-17 上传一个 72,275 字节的 `.xlsx`。网关先报告 `UploadFileInfo` 成功，约 10 秒后
`UploadFile` 返回 `212`。Excel 解析服务已经报告解析成功，随后又打印了 `Connection reset by peer`
和 `Broken pipe`。文件服务稍后显示 `Revived Socket`，但这次上传仍然失败。

**直接原因是文件服务拒收了超过 brpc 消息上限的解析响应。** 该次响应为 96,559,187 字节
（约 92.1 MiB），接收上限为 67,108,864 字节（64 MiB）。前端上传的文件大小、解压后的工作表
和 RPC 实际传输的字节数是三个不同的量。

### 如何定位

1. 先查 [错误码定义](../common/errorHandler.h)。`FILE_RPC_ERROR = 212` 包含无可用节点、
   RPC 通信失败和依赖服务返回无效数据。仅看网关的 `212` 无法确定是哪次调用失败。
2. 按相同的 `requestId` 对照网关、文件和 Excel 服务日志，再用 `fileId` 找文件服务的错误行。
   本次请求为 `req_1797515945073_neeq52lpn`。brpc 自身的日志没有请求 ID 时，对照时间和对端端口。

   | 时间 | 证据 | 可以确定的事实 |
   | --- | --- | --- |
   | 14:00:23 | 网关 `UploadFileInfo` 成功 | 文件元数据已经保存，文件内容和工作表尚未完成导入 |
   | 14:00:23 | 9003 返回一个工作表，FastDFS 下载成功 | 文件可读，工作表列表调用成功 |
   | 14:00:33 | 9003 输出 `Excel 解析 RPC 完成` | 已构造响应，调用方能否收到还要查 9004 |
   | 14:00:33 | 9004 从 `172.18.0.6:9003` 收到超限报文 | 接收端关闭连接，`ParseExcel` 失败，还未调用数据库导入 |
   | 随后 | 9003 报 `Broken pipe`，9004 报 `Revived Socket` | 对端已断开，后续健康检查恢复了连接，原请求没有重试 |

3. 在**文件服务**终端寻找下面三条关键信息。此次错误明确发生在消息长度检查，增加 RPC 超时无效。

   ```text
   body_size=96559187 from 172.18.0.6:9003 is too large
   A message from 172.18.0.6:9003(protocol=baidu_std) is bigger than 67108864 bytes
   解析Excel RPC失败 ... reason=[E22]Close Socket ... too big data
   ```

4. 从 [FileBusiness::uploadFile](fileBusiness.cc) 的 `parseController.Failed()` 往后看。
   该分支抛出 `FILE_RPC_ERROR` 并进入上传补偿。失败后可在业务库检查文件状态，查询时换成实际文件 ID。

   ```sql
   SELECT f.fileId, f.fileSize, LENGTH(f.fdfsFileId) AS storage_id_length,
          (SELECT COUNT(*) FROM tbl_worksheet w WHERE w.fileId = f.fileId) AS sheet_count
   FROM tbl_fileInfo f
   WHERE f.fileId = '957b_26ac1bc4_0000';
   ```

   本次查询的存储 ID 长度和工作表映射数都是 0，元数据仍在。补偿会尝试删除本次上传的 FastDFS 对象。
   如有清理失败日志，按日志中的文件 ID 核查远端状态。连接恢复后仍需重新上传原文件。

### 修复与边界

- [ExcelParser::parseWorksheet](../svc_excelParserService/excelParser.cc) 从末行向上查找有值或公式的单元格，
  以实际内容确定末行和最右列。原实现按工作表记录的最大范围展开，远端只有格式的单元格也可能使范围扩大。
  每个空单元格仍会生成带 `Empty` 类型的 Protobuf 消息。现在跳过尾部纯格式区域，保留数据内部的空行、
  空列及无缓存值的公式。本次原文件未留存，尾部格式引发膨胀已用构造的工作簿复现，原表的具体分布未知。
- [ExcelParserServiceImpl::ParseExcel](../svc_excelParserService/excelParserServiceImpl.cc) 使用 brpc 的
  Snappy 压缩 `baidu_std` 响应。文件服务收到后由 brpc 自动解压。
  `FileBusiness::uploadFile` 再为发往数据库服务的 `ImportExcelData` 请求开启同样的压缩。
  两次传输是独立的，第一段的压缩设置不会带到第二段。
- 保留原有消息上限、超时和 Proto。解析成功日志里的 `bytes` 是压缩前的 Protobuf 大小。
  排查实际传输是否超限时仍以接收端 brpc 的 `body_size` 为准。若压缩后仍超过上限，需要按批拆分工作表。

### 如何验证

在 `chat2Data` 目录使用已配置的 Release 构建目录。集成测试需要可用的 FastDFS 以及下方测试章节所列的
MySQL 和 Redis 测试配置。确认两个用例实际执行，跳过不算通过。

```bash
cmake --build build/aiRelease --target excel_parser_service file_service \
    chat2_data_excel_excelParser_test chat2_data_file_fileBusiness_test -j2
./test/svc_excelParserService/excelParser/excelParserTest --gtest_filter='*IgnoresTrailingFormattingOnly'
./test/svc_fileService/fileBusiness/fileBusinessTest --gtest_filter='*CompressesWorksheetAcrossBothRpcCalls'
```

1. 工作簿在 `J1048576` 只有样式，最后一个公式位于 `C3`。预期得到 3 列、2 个数据行，保留中间空行。
2. 仅在测试进程中将 brpc 上限临时调至 16 KiB，上传含 64 KiB 重复文本的工作表。
   解析响应和导入请求均须通过，再预览第 256 行，核对总行数和最后一行的文本。

2026-12-17 使用 Release 构建验证了上述两个用例。Excel 和文件服务共 9 组、63 个测试全部通过，无跳过。
集成测试使用真实 FastDFS、独立的 MySQL 和 Redis 测试实例，数据库导入 RPC 使用内存 SQLite。
原始文件没有留存，尚未用它复测。

在开发环境分别重启 Excel 解析服务和文件服务后，用原文件重新上传，确认网关 `UploadFile` 成功、
文件服务输出 `Excel原文件及映射保存完成`，再检查预览行数及内容。

## 构建与运行

```bash
cmake --build build/fileRelease --target file_service --parallel 2
./build/fileRelease/svc_fileService/fileService \
    --flagfile=svc_fileService/chat2Data.conf \
    --fromenv=mysql_password,redis_password
```

gflags 从 `FLAGS_mysql_password`、`FLAGS_redis_password` 环境变量读取认证信息；示例配置不保存密码。
实际公布地址需与部署网络一致，可用 `--service_addr=实际地址:9004` 覆盖默认值。
默认监听 9004、注册为 `FileService`，使用 `userService` 和 `ExcelParserService` 作为依赖服务名。
端口、服务名、地址、认证、大小上限和超时均可配置。日志使用项目 `bite_scaffold` 封装。
SIGINT/SIGTERM 由主线程处理，退出时先停止监听并等待全部 RPC，再停止发现并释放 FastDFS。
构建器每进程仅构建一个文件服务器，独占 SDK 的进程级状态；成功后重复 build 返回同一实例。

外部脚手架需要 `patches/fdfsLifecycle.patch`：初始化失败抛异常，关停时释放连接池，删除不存在的对象视为成功。
它与原有 RPC 工厂补丁一起保存在业务仓库，本机已更新 Release 安装包。

## 测试

```bash
cmake --build build/fileRelease --target \
    chat2_data_file_fileData_test chat2_data_file_worksheetData_test \
    chat2_data_file_fileBusiness_test chat2_data_file_rpcImpl_test \
    chat2_data_file_rpcServer_test chat2_data_error_handler_test --parallel 2
ctest --test-dir build/fileRelease -R 'chat2_data_(file_.*|error_handler)_test' --output-on-failure
```

测试使用真实后端，需要 `CHAT2DATA_MYSQL_PASSWORD`、`CHAT2DATA_REDIS_PASSWORD`；认证不输出到日志。
可通过 `CHAT2DATA_MYSQL_HOST/PORT/USER`、`CHAT2DATA_REDIS_HOST/PORT/USER/DB`、
`FDFS_TEST_TRACKER`、`ETCD_TEST_ENDPOINT` 覆盖开发环境地址。
每个测试进程创建独立的 `chat2data_file_test_` 前缀 schema，执行 ODB 生成 SQL，再删除该 schema；
测试账号需有创建、删除测试 schema 的权限，不使用业务数据库或清空 Redis。
没有提供认证环境变量时后端测试明确跳过，跳过不代表验证通过。

测试用例包含事务更新与回滚、实际外键、固定 TTL、缓存故障、上传竞争、解析失败补偿、权限隔离、
二进制附件、全部 11 个 RPC 的失败响应、绑定重试和入口顺序、真实注册和监听端口回收。
删除业务用例包含首次缓存清理失败时保留数据库记录，以及延迟第二次删除清理期间回填的文件和映射缓存。
业务测试使用真实 Excel RPC，用户服务使用只实现会话校验的测试服务器。
