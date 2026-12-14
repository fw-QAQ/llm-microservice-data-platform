#pragma once

#include <string>

#include "databaseSchema.h"
#include "sqlValidator.h"

namespace databaseService {

/**
 * @brief 业务层通过同一套接口使用 MySQL 和 SQLite。表名如何加引号、参数如何绑定由具体驱动处理。
 * @note 每个实例同一时刻只供一个调用方使用。事务属于连接，中途换实例会让后续 SQL 脱离原事务。
 *       调用前初始化 bitelog 日志。表副本的归属和访问权限由业务层确认，驱动不自动复制原表。
 *       执行接口要求以分号结束的单条 SQL；失败抛 Chat2DataException，不交付部分读取的结果。
 *       QueryResult 按值返回并自行保存结果数据，查询完成后不依赖数据库原生结果句柄。
 */
class IDatabase {
public:
    /** @brief 允许通过 IDatabase 指针销毁具体驱动，由具体驱动释放其连接。 */
    virtual ~IDatabase() = default;
    /**
     * @brief 按构造时保存的配置建立连接，已经连接时直接返回。
     * @throws chat2Data::Chat2DataException 建立连接或初始化连接选项失败时抛 DB_CONNECTION_ERROR。
     */
    virtual void connect() = 0;
    /** @brief 关闭连接并放弃未提交事务；可重复调用，不抛异常，清理失败仅记录日志。 */
    virtual void disconnect() noexcept = 0;
    /** @brief 读取驱动记录的状态。true 只表示本地尚未发现断开，要确认数据库仍可用需调用 testConnection()。 */
    virtual bool isConnected() const noexcept = 0;
    /** @brief 读取驱动的只读配置。返回 true 时业务层拒绝写入，false 时仍受数据库权限限制。 */
    virtual bool isReadOnly() const noexcept = 0;
    /**
     * @brief 实际探测数据库是否可用，不自动重新连接。
     * @return 探测成功返回 true，未连接或探测失败返回 false。
     * @throws chat2Data::Chat2DataException MySQL 当前线程的客户端环境初始化失败时抛 DB_CONNECTION_ERROR。
     */
    virtual bool testConnection() = 0;
    /**
     * @brief 执行查询类 SQL，完整读取结果后交给调用方。
     * @param sql 以分号结束的单条查询，类型应为 SELECT、SHOW 或 DESC，具体语法还须由目标数据库支持。
     * @return 独立保存列名、列类型和所有行的结果对象，零行查询仍保留列信息。
     * @throws chat2Data::Chat2DataException 未连接、SQL 校验失败、数据库执行或结果读取失败时抛对应错误。
     */
    virtual QueryResult executeQuery(const std::string& sql) = 0;
    /**
     * @brief 执行插入、更新、删除或表结构修改等 SQL。
     * @param sql 以分号结束的单条修改语句，允许范围由 SQLValidator 和具体数据库共同决定。
     * @return 完整执行后的结果；数据写入记录实际影响行数，建表等结构操作的影响行数为 0。
     * @throws chat2Data::Chat2DataException 未连接、SQL 校验失败、执行失败或违反驱动事务限制时抛对应错误。
     */
    virtual QueryResult executeUpdate(const std::string& sql) = 0;
    /**
     * @brief 先编译带占位符的查询，再按位置绑定值。参数里的引号会作为数据传入，查询结构保持不变。
     * @param sql 以分号结束的单条查询，使用数据库支持的参数占位符，不用占位符替代表名或列名。
     * @param params 按数据库参数位置顺序排列的值，数量必须与预编译语句的参数数量相同。
     * @return 独立保存列信息和全部数据行的结果对象，零行也是正常查询结果。
     * @throws chat2Data::Chat2DataException 参数数量或绑定失败抛 DB_BIND_ERROR，其他失败抛对应数据库错误。
     */
    virtual QueryResult executePreparedQuery(const std::string& sql, const PreparedParams& params) = 0;
    /**
     * @brief 编译并绑定修改类 SQL 的数据参数，保留字符串的实际字节长度和 SQL NULL。
     * @param sql 以分号结束的单条修改语句，占位符只用于数据值，表名和列名需通过名称引用接口组织。
     * @param params 按数据库参数位置顺序排列的值，数量必须与预编译语句的参数数量相同。
     * @return 完整执行后的结果，影响行数规则与 executeUpdate 相同；支持的返回数据也会完整读取。
     * @throws chat2Data::Chat2DataException 绑定、执行、结果读取或事务限制检查失败时抛对应错误。
     */
    virtual QueryResult executePreparedUpdate(const std::string& sql, const PreparedParams& params) = 0;
    /**
     * @brief 在当前连接开启事务，后续 SQL 使用同一驱动实例执行。
     * @throws chat2Data::Chat2DataException 未连接抛 DB_NOT_CONNECTED，重复开启或后端失败抛 DB_TRANSACTION_ERROR。
     * @note 不支持嵌套事务；MySQL 的回滚保证要求目标表使用支持事务的存储引擎。
     */
    virtual void beginTransaction() = 0;
    /**
     * @brief 提交当前连接上已经开启的事务，不自动重试写入或提交。
     * @throws chat2Data::Chat2DataException 未连接抛 DB_NOT_CONNECTED，无事务或提交失败抛 DB_TRANSACTION_ERROR。
     * @note 服务器可能已提交但响应在途中丢失。提交报错时先确认结果，直接重试可能重复写入。
     */
    virtual void commit() = 0;
    /**
     * @brief 回滚当前连接的未提交事务，已连接且没有事务时直接返回，可用于异常后的重复清理。
     * @throws chat2Data::Chat2DataException 未连接抛 DB_NOT_CONNECTED，回滚失败抛 DB_TRANSACTION_ERROR。
     */
    virtual void rollback() = 0;
    /**
     * @brief 为单个表名或列名加上数据库要求的引号。预编译占位符只能传值，不能用来传表名。
     * @param name 一个符合项目列名规则的名称，不包含已有引号；db.table 路径由调用方逐段引用后用点连接。
     * @return MySQL 返回反引号包住的名称，SQLite 返回双引号包住的名称，不要求已建立连接。
     * @throws chat2Data::Chat2DataException 名称不符合规则时抛 DB_INVALID_ARGUMENT。
     */
    virtual std::string quoteIdentifier(const std::string& name) const = 0;
    /** @brief 返回实际连接的 SQL 引号和转义规则，供业务分析与驱动执行保持一致；调用时持有连接操作锁。 */
    virtual SQLDialect getSQLDialect() const = 0;
};

}  // namespace databaseService
