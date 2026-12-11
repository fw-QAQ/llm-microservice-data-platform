# 数据库驱动层

当前实现位于 `dbDriver/`，命名空间为 `databaseService`，提供静态库目标
`chat2_data_db_driver`（别名 `chat2Data::dbDriver`）。本阶段没有 RPC 服务或服务可执行文件。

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

用户/AI 修改原表前，后续业务层负责复制结构与数据、记录映射、调整表引用，并确认目标副本归属。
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

SQLite 以读写/允许创建模式打开文件，不创建父目录；`:memory:` 为当前连接独占内存库。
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
