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
- 删除先调用数据库服务清理动态表或 SQLite 下载连接，再处理 FastDFS，元数据采用延迟双删：先删除文件和工作表映射缓存，再删除固定表记录及级联映射，
  等待 500 毫秒后再次删除这两类缓存，请求在第二次删除完成后返回成功。
  首次缓存删除失败时不继续删除数据库；第二次缓存删除失败时报告异常，此时数据库记录已经删除。
  SDK 对远端已不存在返回删除完成，因此 FastDFS 已删、数据库删除失败的情况可重试。
  多个系统之间不提供原子事务；进程异常终止时不自动执行跨系统恢复。
- 缓存键为 `file:<fileId>`、`worksheet:<fileId>`。Hash 字段分别用 JSON 编码，固定三天 TTL。
  读缓存未命中才查 DB 并回填；保存和更新在 DB 提交后删除缓存，删除文件采用上述延迟双删，普通读取不续期。
  缓存损坏或后端故障抛项目异常；缓存清理失败时，数据库是否已经修改取决于失败发生的业务阶段。

## 暂缓接口

数据库依赖已接入，上传在解析后调用 ImportExcelData 建表导入，全部成功才提交映射。
失败尝试删除本次表；清理 RPC 失败时保留映射和原文件供再次删除定位。
PreviewExcel 先检查文件归属，再按映射调用 GetTableData 返回原始工作表的分页数据。
SQLite 删除通过现有 DisconnectDatabase 的可选业务 file_id 请求后端回收本地文件，网页不传本地路径。

AI 子服务相关功能继续暂缓：
- `HandleFileChatSessionMap` 在 AI 服务能够验证聊天会话前不写入未验证关联，返回同一未就绪错误。

网关已有文件 HTTP 转发；聊天关联仍等待 AI 服务。数据库服务注册名默认 DataBaseService，可用 --db_service 覆盖。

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
二进制附件、全部 11 个 RPC 的失败响应、未就绪接口、真实注册和监听端口回收。
删除业务用例包含首次缓存清理失败时保留数据库记录，以及延迟第二次删除清理期间回填的文件和映射缓存。
业务测试使用真实 Excel RPC，用户服务使用只实现会话校验的测试服务器。
