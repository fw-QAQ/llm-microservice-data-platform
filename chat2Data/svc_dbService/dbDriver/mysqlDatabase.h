#pragma once

#include <string>

#include <mysql/mysql.h>

#include "database.h"
#include "sqlValidator.h"

namespace chat2Data { enum class ErrorCode : int; }

namespace databaseService {

/**
 * @brief 使用 MySQL 客户端库实现同步查询、修改和事务，每个对象独占一个物理连接。
 * @note 通用调用约定见 IDatabase；SQL 结果完整读入 QueryResult 后返回，原生结果和语句资源在内部释放。
 */
class MySQLDatabase : public IDatabase {
public:
    /**
     * @brief 复制并检查配置，等待 connect 建立实际连接。
     * @param config MySQL 连接配置，超时单位为秒，扩展选项按 MySQLConfig 约定填写。
     * @throws chat2Data::Chat2DataException 配置字段无效时抛 DB_INVALID_ARGUMENT。
     */
    explicit MySQLDatabase(const MySQLConfig& config);
    /** @brief 调用 disconnect 关闭连接并放弃未提交事务，不影响其他驱动使用的全局客户端环境。 */
    ~MySQLDatabase() override;
    MySQLDatabase(const MySQLDatabase&) = delete;
    MySQLDatabase& operator=(const MySQLDatabase&) = delete;

    /** @brief 设置超时等基础选项，连接后读取 sql_mode 统一 SQL 读取规则；失败抛 DB_CONNECTION_ERROR。 */
    void connect() override;
    /** @brief 关闭已有连接并清空连接、事务标记，可重复调用且不抛异常。 */
    void disconnect() noexcept override;
    /** @brief 读取本地连接标记。 @return true 为可继续尝试使用，false 为未连接或已标记失效。 */
    bool isConnected() const noexcept override;
    /** @brief 通过 mysql_ping 探测连接。 @return 成功为 true，未连接或探测失败为 false，不自动重连。 */
    bool testConnection() override;
    /** @brief 执行单条查询并按值返回全部数据，SQL、结果和异常约定见 IDatabase::executeQuery。 */
    QueryResult executeQuery(const std::string& sql) override;
    /** @brief 执行单条修改并返回结果；事务内拒绝建表、删表等会隐式提交的结构操作。 */
    QueryResult executeUpdate(const std::string& sql) override;
    /** @brief 用 ? 按 params 顺序绑定查询，返回完整结果；SQL 校验与异常约定见 IDatabase。 */
    QueryResult executePreparedQuery(const std::string& sql, const PreparedParams& params) override;
    /** @brief 用 ? 按 params 顺序绑定修改数据，保留字符串字节长度，返回完整结果及影响行数。 */
    QueryResult executePreparedUpdate(const std::string& sql, const PreparedParams& params) override;
    /** @brief 关闭自动提交以开启事务；重复开启或后端失败抛 DB_TRANSACTION_ERROR，未连接另报连接错误。 */
    void beginTransaction() override;
    /** @brief 提交事务并恢复自动提交；后端提交或恢复失败抛 DB_TRANSACTION_ERROR，标记连接失效且不重放写入。 */
    void commit() override;
    /** @brief 回滚事务并恢复自动提交，无事务直接返回；后端失败抛 DB_TRANSACTION_ERROR 并标记连接失效。 */
    void rollback() override;
    /** @brief 将合法的单个 name 用反引号包住并返回，非法名称抛 DB_INVALID_ARGUMENT，不要求已连接。 */
    std::string quoteIdentifier(const std::string& name) const override;

private:
    class ParamBinder;  // 保存预编译绑定数据，覆盖绑定及执行全过程。
    class ResultBinder;  // 绑定字符串结果缓冲区，并对截断字段扩容补读。
    /**
     * @brief 统一执行四个 SQL 入口的校验、发送、结果读取和成功标记流程。
     * @param sql 待执行的单条 SQL，校验后使用同一份去注释文本执行。
     * @param params nullptr 使用普通执行接口，非空指针使用预编译接口，参数只在本次调用期间借用。
     * @param query true 要求查询类型，false 要求修改类型。
     * @return 独立保存结果的 QueryResult，数据写入记录影响行数，结构操作为 0。
     * @throws chat2Data::Chat2DataException 连接、校验、预编译、绑定、执行或读取失败时抛对应项目错误。
     */
    QueryResult execute(const std::string& sql, const PreparedParams* params, bool query);
    /** @brief 确认已连接并准备当前线程环境；未连接抛 DB_NOT_CONNECTED，线程初始化失败抛 DB_CONNECTION_ERROR。 */
    void requireConnected();
    /**
     * @brief 记录数据库错误上下文，必要时标记连接失效，再统一抛出项目异常。
     * @param code 要抛出的项目错误码。
     * @param stage 固定的失败阶段说明，用于定位日志，不包含 SQL 或数据值。
     * @param nativeCode MySQL 原生错误码；sqlState 为空时改从当前连接读取错误码。
     * @param sqlState MySQL 的五字符错误状态说明；nullptr 表示从当前连接读取。
     * @throws chat2Data::Chat2DataException 总是抛出 code，不在此处关闭仍被局部语句使用的连接。
     */
    [[noreturn]] void fail(chat2Data::ErrorCode code, const char* stage, unsigned int nativeCode = 0,
                          const char* sqlState = nullptr);

    MySQLConfig _config;  // 当前对象独立保存的连接配置。
    MYSQL* _connection = nullptr;  // 当前对象独占的连接，在 disconnect 中关闭。
    bool _connected = false;  // true 允许继续使用，false 表示未连接或故障失效，需要显式调用 connect。
    bool _inTransaction = false;  // true 表示驱动开启的事务尚未结束，false 表示没有此类事务。
    SQLDialect _dialect;  // 保存当前连接 sql_mode 中的引号与转义规则，保证校验器和服务器按同一方式读取 SQL。
};

}  // namespace databaseService
