#pragma once

#include <memory>

#include "dbService.pb.h"

namespace databaseService {
class DBBusiness;

// 数据库 RPC 层接收协议字段，调用 DBBusiness，再把结果写入响应。请求和响应指针由框架管理。
// 各接口回显 request_id，抛出异常时清除未完成的结果，填写 error_code 和 error_msg。
class DBServiceImpl : public chat2Data::DatabaseService::DatabaseService {
public:
    /** @brief 接收业务对象，空依赖抛 DB_INVALID_ARGUMENT；请求约束由业务入口负责。 */
    explicit DBServiceImpl(std::shared_ptr<DBBusiness> business);

    /** @brief 建立连接并返回连接 ID。SQLite 由文件服务核对归属，数据库服务从 FastDFS 直接下载。 */
    void ConnectDatabase(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::ConnectDatabaseRequest* request,
        chat2Data::DatabaseService::ConnectDatabaseResponse* response,
        google::protobuf::Closure* done) override;

    /** @brief 按连接 ID 关闭一个连接，或在删除 SQLite 源文件前按业务文件 ID 回收关联连接。 */
    void DisconnectDatabase(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::DisconnectDatabaseRequest* request,
        chat2Data::DatabaseService::DisconnectDatabaseResponse* response,
        google::protobuf::Closure* done) override;

    /** @brief 列出可供用户选择的表，过滤当前连接已登记的副表。 */
    void ListTables(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::ListTablesRequest* request,
        chat2Data::DatabaseService::ListTablesResponse* response,
        google::protobuf::Closure* done) override;

    /** @brief 按 force_original 选择原表或当前用户的副表，返回表头、当前页数据和总行数。 */
    void GetTableData(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::GetTableDataRequest* request,
        chat2Data::DatabaseService::GetTableDataResponse* response,
        google::protobuf::Closure* done) override;

    /** @brief 执行一条 SQL。查询读取指定表，修改在新建的副表上执行，响应通过 is_query 区分两类结果。 */
    void ExecuteSQL(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::ExecuteSQLRequest* request,
        chat2Data::DatabaseService::ExecuteSQLResponse* response,
        google::protobuf::Closure* done) override;

    /** @brief 查询连接有哪些副表，供调用方判断当前是否有修改结果可查看。 */
    void GetConnTempTables(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::GetConnTempTablesRequest* request,
        chat2Data::DatabaseService::GetConnTempTablesResponse* response,
        google::protobuf::Closure* done) override;

    /** @brief 返回指定表的建表语句，让模型了解字段名称、类型和约束。 */
    void GetTableStruct(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::GetTableStructRequest* request,
        chat2Data::DatabaseService::GetTableStructResponse* response,
        google::protobuf::Closure* done) override;

    /** @brief 以 JSON 返回样本数据，供模型了解字段取值。未指定数量时取十条。 */
    void GetSampleData(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::GetSampleDataRequest* request,
        chat2Data::DatabaseService::GetSampleDataResponse* response,
        google::protobuf::Closure* done) override;

    /** @brief 为解析后的工作表建表并导入，提交成功后返回表名和导入行数。 */
    void ImportExcelData(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::ImportExcelDataRequest* request,
        chat2Data::DatabaseService::ImportExcelDataResponse* response,
        google::protobuf::Closure* done) override;

    /** @brief 删除工作表原表及其副表。部分失败时保留两份表名列表，便于调用方判断哪些表需要重试。 */
    void DropTableExcel(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::DropTableExcelRequest* request,
        chat2Data::DatabaseService::DropTableExcelResponse* response,
        google::protobuf::Closure* done) override;

    /** @brief 用户退出时关闭个人连接并清理其副表，保留其他用户仍需使用的共享连接。 */
    void DeleteUserAllConn(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::DeleteUserAllConnRequest* request,
        chat2Data::DatabaseService::DeleteUserAllConnResponse* response,
        google::protobuf::Closure* done) override;

private:
    std::shared_ptr<DBBusiness> _business;  // 覆盖全部在途 RPC 的业务依赖。
};

}  // namespace databaseService
