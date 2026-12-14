#pragma once

#include <string>

#include "database.h"

struct sqlite3;

namespace databaseService {

/**
 * @brief 管理一条 SQLite 连接。文件下载与删除由业务层负责，驱动负责打开、执行 SQL 和关闭句柄。
 * @note 通用调用约定见 IDatabase；每次执行创建局部预编译语句，结果读完后释放语句，调用方独立持有数据。
 */
class SQLiteDatabase : public IDatabase {
public:
    /**
     * @brief 复制并检查 SQLite 配置，等待 connect 打开文件或内存数据库。
     * @param config 非空且不含空字符的路径，:memory: 表示当前连接独享的内存数据库。
     * @throws chat2Data::Chat2DataException 配置无效时抛 DB_INVALID_ARGUMENT。
     */
    explicit SQLiteDatabase(const SQLiteConfig& config);
    /** @brief 关闭连接，未提交修改由 SQLite 回滚，局部预编译语句在其所属操作结束时释放。 */
    ~SQLiteDatabase() override;
    SQLiteDatabase(const SQLiteDatabase&) = delete;
    SQLiteDatabase& operator=(const SQLiteDatabase&) = delete;
    /** @brief 只读模式打开已有文件，读写模式允许新建文件。父目录须已存在，打开或探测失败抛 DB_CONNECTION_ERROR。 */
    void connect() override;
    /** @brief 关闭已有连接并清除本地连接标记，可重复调用，清理失败只记录日志。 */
    void disconnect() noexcept override;
    /** @brief 读取本地连接标记。 @return true 表示已成功打开且尚未关闭，false 表示未打开或已关闭。 */
    bool isConnected() const noexcept override;
    /** @brief 返回打开 SQLite 文件时使用的只读配置，true 表示只读，false 表示读写。 */
    bool isReadOnly() const noexcept override;
    /** @brief 读取 sqlite_schema 检查文件内容。成功返回 true，未连接或读取失败返回 false。 */
    bool testConnection() override;
    /** @brief 编译并执行单条查询，按值返回全部行和列信息，SQL、结果及异常约定见 IDatabase。 */
    QueryResult executeQuery(const std::string& sql) override;
    /** @brief 编译并执行单条修改，返回实际影响行数；支持的 RETURNING 返回数据也完整读取。 */
    QueryResult executeUpdate(const std::string& sql) override;
    /** @brief 按 SQLite 参数位置绑定 params 并执行查询，字符串字节长度和 SQL NULL 保持不变。 */
    QueryResult executePreparedQuery(const std::string& sql, const PreparedParams& params) override;
    /** @brief 按 SQLite 参数位置绑定 params 并执行修改，按值返回完整结果，绑定或执行失败抛对应项目错误。 */
    QueryResult executePreparedUpdate(const std::string& sql, const PreparedParams& params) override;
    /** @brief 执行 BEGIN 开启事务，已有事务或后端失败抛 DB_TRANSACTION_ERROR，未连接另报连接错误。 */
    void beginTransaction() override;
    /** @brief 执行 COMMIT 提交事务，无事务或失败抛 DB_TRANSACTION_ERROR；失败后保留 SQLite 的实际事务状态。 */
    void commit() override;
    /** @brief 执行 ROLLBACK 放弃未提交修改，无事务直接返回，后端失败抛 DB_TRANSACTION_ERROR。 */
    void rollback() override;
    /** @brief 将合法的单个 name 用双引号包住并返回，非法名称抛 DB_INVALID_ARGUMENT，不要求已连接。 */
    std::string quoteIdentifier(const std::string& name) const override;
    /** @brief 返回 SQLite 的名称引用和字符串读取规则。 */
    SQLDialect getSQLDialect() const override;

private:
    class ParamBinder;  // 按参数位置登记值，执行前先确认数量与语句中的位置数一致。
    class ResultReader;  // 逐行执行并读取数据，在语句释放前把值复制到返回结果。
    /**
     * @brief 普通 SQL 和带参数的 SQL 都先编译成语句，再按需绑定参数，最后执行并读取完整结果。
     * @param sql 待执行的单条 SQL，按 SQLite 注释、引号和转义规则校验。
     * @param params 按预编译语句参数位置排列的值，无参数时为空列表。
     * @param query true 要求查询类型且语句只读，false 要求修改类型。
     * @return 自行保存全部行和列信息的 QueryResult，成功标记仅在完整执行后设置。
     * @throws chat2Data::Chat2DataException 未连接、校验、预编译、参数绑定或读取失败时抛对应项目错误。
     */
    QueryResult execute(const std::string& sql, const PreparedParams& params, bool query);

    SQLiteConfig _config;  // 当前驱动独立保存的连接配置。
    sqlite3* _connection = nullptr;  // 当前对象独占，在 disconnect 中关闭。
    bool _connected = false;  // true 表示已完成打开和连接初始化，false 表示未打开或已关闭。
};

}  // namespace databaseService
