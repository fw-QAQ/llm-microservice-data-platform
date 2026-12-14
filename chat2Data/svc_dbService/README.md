# 数据库子服务

命名空间为 `databaseService`。正式目标 `db_service` 从本目录 `main.cc` 构建，二进制名称为
`dbService`；默认端口 9005，注册名沿用 `DataBaseService`。

## 服务层和业务流程

- `DBConnMgr::createConnection/getConnection/getExpiredConnections`：登记连接、返回稳定记录并扫描空闲连接。
  驱动由业务层创建并连接，每个连接的操作锁覆盖探测、事务、复制和关闭。
- `DBBusiness::executeSQL`：查询保持原表；修改前删除旧副本，重新复制原表并改写 SQL。
  不累积前一次修改。AI 不允许创建业务表；内部导入和副本创建可以建表。
  ALTER、UPDATE、INSERT、DELETE、REPLACE、表删除和索引操作沿用驱动允许范围。
- `SQLValidator::rewriteSQL`：按表引用位置改写，不替换字符串和普通同名列；SQLite 索引另行命名。
- `DBBusiness::importExcelData`：建立独立自增行主键，业务列通过参数绑定按每批最多 100 行导入。
  原 Excel 有 id 时使用不冲突的系统列名；同名物理表拒绝覆盖。
- `GetTableData` 分页时传原表名。`force_original` 为 true 时读取原表，false 或省略时优先读取当前用户
  在该连接上对应的副表，没有匹配的副表就读取原表。总行数和当前页使用同一张表。
  文件服务预览 Excel 时显式传 true。直接调用 C++ 方法 `DBBusiness::getTableData` 时保留默认值 true。
  分页默认第 1 页、每页 50 行，最大每页 1000 行。字符串单元格的 NULL 返回空串。
- `DBBusiness::getTableStruct/getSampleData` 仍按指定表名读取结构和样本，默认采样十行，采样 JSON 保留 NULL。
- `DBServiceImpl`：实现现有 11 个 RPC，保留请求 ID、部分删除结果和项目错误码。
- `DBServerBuilder::build`：初始化 FastDFS、默认 MySQL、业务与接口，监听成功后完成发现及注册。
- `DBServer::stop`：等待在途 RPC 后停止扫描、清理连接和下载文件，再停止发现并释放 SDK。

SQLite 连接请求传业务 fileId 和真实 sessionId，文件服务 GetSQLiteFile 核对归属后返回 FastDFS ID 和原文件名。
数据库服务直接从 FastDFS 下载，默认保存到 main.cc 所在目录下的 `build/sqlite/原数据库名_<UUID>.db`。
例如两次连接 `sales.2026.db` 会生成两个不同的 `sales.2026_<UUID>.db`，readonly 控制各自的打开方式。
断开连接或连接失败后只清理对应的数据库文件、日志和共享内存文件，保留下载目录及其他连接的文件。
DisconnectDatabase 原有按连接 ID 断开保持可用；兼容增加 file_id/user_id，供已校验归属的文件服务在删除文件前
回收关联连接。GetConnTempTables 兼容增加 session_id，RPC 数量、名称和已有字段编号不变。
内部 RPC 沿用现有服务信任边界，部署时不应将其直接暴露为无需网关鉴权的公网入口。

清理线程每五分钟扫描，空闲超过一小时才回收，跳过运行中的操作和 excel_default。
用户退出调用 DeleteUserAllConn，清理用户普通连接和其 Excel 副本，保留原表及共享连接。
副本映射和连接 ID 在进程内维护；进程异常退出后，不承诺自动恢复 MySQL 中尚未删除的副表。

## 待修复的 excel_default 共享连接表级鉴权问题

多个用户共用 `excel_default`，`DBBusiness::checkOwner` 对该连接跳过创建者检查。
登录会话只能确认用户身份，无法证明请求中的表属于该用户。

- `ListTables` 过滤系统表和已登记的副表后，仍可能列出其他用户的工作表。
- `GetTableData` 自动选副表时会核对创建者，但没有校验请求指定的物理表名。
  直接指定他人的原表名或副表名仍有越权读取风险。`forceOriginal` 只控制选表，不能作为授权依据。

后续接入网页查询时，应由服务端取得业务文件 ID，复用文件服务 `GetWorksheetDBTables` 的文件归属检查和
工作表映射。列表只展示当前用户有权访问的工作表，分页先验证原表归属，再由服务端选择副表，
禁止直接指定其他用户的物理表名。普通 MySQL、SQLite 连接继续按连接归属校验。

验收时用两个账号分别上传 Excel，确认彼此看不到对方的表名。直接请求对方的原表或副表时，
无论 `forceOriginal` 取 true、false 还是省略，都应拒绝访问。本人仍能查看原始数据与自己的修改结果。

## 服务构建与配置

```bash
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --target db_service file_service user_service -j 2
./build/svc_dbService/dbService --fromenv=mysql_password
```

使用 --mysql_host/port/user/database 配置已经存在的 Excel 业务库，--sqlite_directory 指定下载根目录，
--service_addr 指定其他服务可达的地址。默认连接在启动时建立，失败不完成服务注册。
文件服务默认发现 DataBaseService，用户服务 main 也配置这一依赖；退出清理失败保留登录会话以供重试。
网关数据库 HTTP 路由仍属于独立接入范围，本服务提供 RPC。

## 驱动层

`dbDriver/` 提供静态库目标 `chat2_data_db_driver`（别名 `chat2Data::dbDriver`）。

## 类与调用流程

- `MySQLConfig`、`SQLiteConfig`：保存连接配置，在具体驱动构造时检查。
- `PreparedParam`：包装 NULL、有符号 64 位整数、有限浮点数、字符串和布尔参数。
- `QueryResult`：保存列名、列类型、类型化单元格及影响行数，调用 `toJson()` 输出 JSON。
- `SQLValidator`：去注释、识别语句类型、检查单语句和危险模式、提取表引用。
- `IDatabase`：提供连接、心跳、普通/预编译执行、事务和标识符引用接口。
- `MySQLDatabase`、`SQLiteDatabase`：直接调用各自的 C API；局部资源类负责释放语句和结果集。
- `DatabaseFactory`：线程安全地注册和创建未连接的驱动，返回 `std::unique_ptr<IDatabase>`。

调用顺序为 `createDatabase(type, config)` → `connect()` → 执行 SQL → `disconnect()`。
使用前须初始化 `bitelog`。一个驱动对象只持有一个物理连接，由调用方独占使用；事务全过程
使用同一实例，不支持嵌套事务。工厂可并发访问，驱动对象不承诺并发调用安全。

配置、预编译、绑定、执行、事务等失败抛出 `Chat2DataException`，错误码为 `DB_*`（300～312）。
成功的零行查询保留列信息。查询与 DDL 的 `affectedRows` 为 0，DML 返回数据库报告的影响行数。
`executePreparedUpdate()` 会完整读取 SQLite `RETURNING` 的结果。

## SQL 与业务边界

SQL 必须以分号结尾且只能包含一条语句。字符串中的分号、注释符保持原样；MySQL 的
`NO_BACKSLASH_ESCAPES`、`ANSI_QUOTES` 根据实际连接的 `sql_mode` 解释。

永久拒绝 `DROP DATABASE`、`DROP SCHEMA`，以及文件导出、危险函数、可执行注释等规则命中的 SQL。
允许表级 INSERT、UPDATE、DELETE、REPLACE、CREATE、ALTER、DROP、TRUNCATE；具体语法仍取决于数据库。
MySQL `SHOW`、`DESC` 不转换为 SQLite 语法，SQLite 不支持 `TRUNCATE`。

用户/AI 修改原表前，业务层负责复制结构与数据、记录映射、调整表引用，并确认目标副本归属。
驱动不会自动复制表，也不会仅凭 `_temp` 等名称后缀判断权限。关键词检查及表名提取不代替业务授权，
参数值应优先通过预编译绑定。

表名提取支持常见 CRUD、JOIN、子查询、顶层 CTE、建表复制和索引目标。SQLite 允许明确列出的只读
元数据函数，如 `pragma_table_info(?)`、`pragma_index_list(?)`，供业务层查询表结构；函数名不计入
业务数据表列表。嵌套 WITH 及其他表值函数当前明确拒绝；DROP INDEX 等仅给出索引名的语句需要
业务层结合元数据定位所属表，不能只依赖提取结果。
完整 SQL 语法由数据库解析。标识符采用项目统一的 64 字符限制，中文按字符计数。

`quoteIdentifier()` 引用单个名称；限定路径应分别引用各段后用点连接。参数绑定不用于表名或列名。
结果保留 NULL 与空串的区别，MySQL 的 DECIMAL、日期以及超出 int64 范围的无符号整数保留字符串。
SQLite 按单元格运行时类型读取，列声明不代表固定的存储类型。当前五种标量不覆盖 BLOB、BIT、
GEOMETRY 等二进制结果，遇到时抛 `DB_UNSUPPORTED_VALUE`。

## 连接配置与资源

MySQL 使用 MySQL 8.0 客户端 C API，当前配置包括地址、端口、账号、数据库、字符集和连接/读写超时（秒）。
连接加密沿用客户端默认协商方式，当前不提供自定义 TLS 模式、CA 证书或客户端证书/私钥配置。
`_options` 支持 `unixSocket`、`compress`（`0`/`1`），未知选项报告配置无效。
`_minPoolSize`、`_maxPoolSize` 保留供上层连接管理使用，当前没有连接池实现。
连接不启用自动重连或多语句，网络故障及提交结果不明确时不会自动重放操作。
MySQL 显式事务期间拒绝 DDL，避免隐式提交使驱动状态失真；事务回滚能力依赖表使用事务型引擎。

SQLite 默认以读写/允许创建模式打开文件；readonly 时只读打开已有文件，不创建父目录；`:memory:` 为当前连接独占内存库。
忙等待为 5000 毫秒，开启外键约束，关闭双引号字符串兼容行为，连接时检查数据库 schema。

C API 原生指针由对应对象独占，析构调用 close/free/finalize；语句和结果集先于连接释放。
驱动禁止复制，断开连接可重复调用，未提交事务随连接关闭而放弃。

## 后续扩展

自定义 SSL/TLS 模式及证书配置暂缓，待部署需求明确后再补充配置字段、参数校验、连接设置和真实后端测试。
当前不设置 `MYSQL_OPT_SSL_MODE`，MySQL 8.0 客户端默认使用 `SSL_MODE_PREFERRED`，
默认行为见 [MySQL 客户端选项说明](https://dev.mysql.com/doc/c-api/8.0/en/mysql-options.html)。

## 构建与测试

沿用项目的 C++17 和已有依赖，从 `chat2Data` 目录执行：

```bash
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --target chat2_data_db_driver -j 2
cmake --build build --target \
  chat2_data_db_databaseSchema_test chat2_data_db_sqlValidator_test \
  chat2_data_db_sqliteDatabase_test chat2_data_db_mysqlDatabase_test \
  chat2_data_db_databaseFactory_test -j 2
ctest --test-dir build -R '^(chat2_data_db_.*_test|chat2_data_error_handler_test)$' --output-on-failure
```

MySQL 真实读写测试需要设置 `CHAT2DATA_MYSQL_HOST`、`CHAT2DATA_MYSQL_USER`、
`CHAT2DATA_MYSQL_DATABASE`，可选 `CHAT2DATA_MYSQL_PASSWORD`、`CHAT2DATA_MYSQL_PORT`、
`CHAT2DATA_MYSQL_SOCKET`。Unix socket 连接的 host 使用 `localhost`。
账号需能在指定测试库中创建、读写和删除测试表；仅操作用例生成的唯一表名，不删除数据库。
缺少必要环境变量时，CTest 明确显示该组跳过；已提供配置但连接失败会报告失败。

测试二进制输出到 `test/svc_dbService/<组件>/<组件>Test`，中间文件在 CMake 构建目录，均不提交。

## 业务和 RPC 测试

```bash
cmake --build build --target chat2_data_db_dbBusiness_test chat2_data_db_rpcImpl_test \
  chat2_data_db_rpcServer_test chat2_data_db_mysqlBusiness_test -j 2
ctest --test-dir build -R '^chat2_data_db_' --output-on-failure
```

SQLite 业务和本机真实 brpc 测试不依赖外部后端。MySQL 业务测试沿用上述环境变量，缺少配置明确跳过。
文件集成测试使用真实数据库 RPC 和 SQLite 内存驱动，固定元数据测试仍需其既有 MySQL/Redis/FastDFS 配置。

## 本次验证记录（2026-12-11）

正式 `db_service`、`file_service`、`user_service` 目标均使用各自 `main.cc` 完成 Debug 构建。
输出分别为 `build/svc_dbService/dbService`、`build/svc_fileService/fileService` 和
`build/svc_userService/userService`。后端口令只通过测试进程环境提供，不写入源码或本文。

本次七组共 82 个测试的功能断言通过，无跳过：SQLite 业务 16、数据库 RPC 3、MySQL 驱动 6、
MySQL 业务 1、文件业务 12、文件 RPC 5、用户业务 39。
真实 MySQL、Redis、FastDFS 均已连通。文件业务和文件 RPC 复测使用更新后的脚手架连接池回收补丁，
此前 FastDFS 连接池的泄漏报告已消除。

数据库 RPC、文件业务和文件 RPC 测试退出时，LSan 仍分别报告 brpc `Server::StartInternal`
内部数据池保留的 264、968、440 字节，导致这些测试进程退出码为 1；功能断言均为零失败。
按当前约定，此项第三方小额内存保留不作为交付阻断，未关闭 Sanitizer 或把退出失败标为测试通过。

另通过临时验证脚本启动正式 `dbService`，使用独立注册名和唯一测试表验证真实 MySQL 默认连接、
FastDFS 初始化、Etcd 注册，以及 RPC 导入、自增主键、原表查询、每次重建副本、结构、采样、禁止 AI 建表和删除。
测试表及副表已清理；SIGTERM 正常停止、进程退出码为 0，注册租约随后回收。
该脚本是开发验证工具，不替代正式服务入口。
