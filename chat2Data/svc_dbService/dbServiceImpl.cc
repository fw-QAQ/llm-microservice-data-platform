#include <limits>
#include <utility>

#include <bite_scaffold/log.h>
#include <brpc/closure_guard.h>

#include "dbBusiness.h"
#include "dbServiceImpl.h"
#include "errorHandler.h"

namespace databaseService {
namespace {

/**
 * @brief 清除半成品结果后填写业务错误，供全部数据库 RPC 复用。
 * @param response 框架提供的非空响应；request_id 保留，其他字段清空。
 * @param code 要返回的项目错误码，不向响应暴露数据库原生错误或认证信息。
 */
template <typename Response>
void setError(Response& response, chat2Data::ErrorCode code) {
    // 转换结果时也可能抛异常。先记住请求 ID，再清空已写入的行或连接 ID，避免调用方误用部分结果。
    const std::string requestId = response.request_id();
    response.Clear();
    response.set_request_id(requestId);
    response.set_error_code(static_cast<int>(code));
    response.set_error_msg(chat2Data::error2String(code));
    WRN("数据库 RPC 失败: method={}, requestId={}, code={}", Response::descriptor()->name(), requestId,
        static_cast<int>(code));
}

}  // namespace

DBServiceImpl::DBServiceImpl(std::shared_ptr<DBBusiness> business) : _business(std::move(business)) {
    if (!_business) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
}

void DBServiceImpl::ConnectDatabase(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::ConnectDatabaseRequest* request,
        chat2Data::DatabaseService::ConnectDatabaseResponse* response,
        google::protobuf::Closure* done) {
    //1.用 ClosureGuard 接管回调，正常返回或抛异常时都会通知 brpc 请求结束
    brpc::ClosureGuard doneGuard(done);
    (void)controller;
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.有会话时以用户服务返回的身份为准。内部调用未传会话时才使用请求中的用户 ID
        std::string userId = _business->resolveUserId(request->session_id(), request->request_id());
        if (userId.empty()) {
            userId = request->user_id();
        } else if (!request->user_id().empty() && request->user_id() != userId) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_ACCESS_DENIED);
        }
        const std::string connectionId = _business->connectDatabase(userId, request->database(),
            request->session_id(), request->request_id());
        response->mutable_result()->set_connection_id(connectionId);
        //3.业务层已成功登记连接，调用方可以用返回的 ID 继续查询
        response->set_error_code(0);
    } catch (const chat2Data::Chat2DataException& error) {
        setError(*response, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("数据库 RPC 未分类异常: requestId={}, reason={}", request->request_id(), error.what());
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    } catch (...) {
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    }
}

void DBServiceImpl::DisconnectDatabase(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::DisconnectDatabaseRequest* request,
        chat2Data::DatabaseService::DisconnectDatabaseResponse* response,
        google::protobuf::Closure* done) {
    //1.保留本次请求 ID，确保关闭失败时能对照文件服务或网关的日志
    brpc::ClosureGuard doneGuard(done);
    (void)controller;
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.用户主动断开时按连接 ID 关闭一条连接，文件服务删除文件前按业务文件 ID 关闭相关连接
        const std::string userId = _business->resolveUserId(request->session_id(), request->request_id());
        if (!request->file_id().empty()) {
            // 同时提供两种 ID 无法确定清理范围，拒绝这次请求。
            if (!request->connection_id().empty()) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
            }
            _business->disconnectFile(userId.empty() ? request->user_id() : userId, request->file_id());
        } else {
            _business->disconnectDatabase(request->connection_id(), userId);
        }
        //3.关闭和清理都完成后才返回成功，调用方收到错误时可以重试
        response->set_error_code(0);
    } catch (const chat2Data::Chat2DataException& error) {
        setError(*response, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("数据库 RPC 未分类异常: requestId={}, reason={}", request->request_id(), error.what());
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    } catch (...) {
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    }
}

void DBServiceImpl::ListTables(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::ListTablesRequest* request,
        chat2Data::DatabaseService::ListTablesResponse* response,
        google::protobuf::Closure* done) {
    //1.清空上次结果，避免当前数据库没有表时返回旧表名
    brpc::ClosureGuard doneGuard(done);
    (void)controller;
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.按会话确认用户，业务层会过滤当前连接已登记的副表
        const std::string userId = _business->resolveUserId(request->session_id(), request->request_id());
        const std::vector<std::string> tables = _business->listTables(request->db_connect_id(), userId);
        //3.按业务层返回的顺序填写表名，空列表也表示查询成功
        for (const std::string& table : tables) {
            response->mutable_result()->add_tables(table);
        }
        response->set_error_code(0);
    } catch (const chat2Data::Chat2DataException& error) {
        setError(*response, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("数据库 RPC 未分类异常: requestId={}, reason={}", request->request_id(), error.what());
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    } catch (...) {
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    }
}

void DBServiceImpl::GetTableData(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::GetTableDataRequest* request,
        chat2Data::DatabaseService::GetTableDataResponse* response,
        google::protobuf::Closure* done) {
    //1.初始化本次分页响应，后续转换失败时由 setError() 清空未完成的数据
    brpc::ClosureGuard doneGuard(done);
    (void)controller;
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.解析会话后把用户 ID 和选表要求交给业务层，未传 force_original 时优先读取自己的副表
        const std::string userId = _business->resolveUserId(request->session_id(), request->request_id());
        const TableDataResult result = _business->getTableData(request->db_connect_id(), request->table_name(),
            request->page_number(), request->page_size(), userId, request->force_original());
        // 列名和类型按同一下标配对，这样即使本页没有数据，仍能显示表头。
        chat2Data::DatabaseService::TableSchemaInfo& schema = *response->mutable_result()->mutable_table_schema();
        for (std::size_t index = 0; index < result._data._columnNames.size(); ++index) {
            chat2Data::DatabaseService::ColumnInfo& column = *schema.add_column_info();
            column.set_name(result._data._columnNames[index]);
            column.set_type(result._data._columnTypes.at(index));
        }
        // 总行数来自整张表，当前页的行数可能少于每页上限。
        chat2Data::DatabaseService::TableData& data = *schema.mutable_table_data();
        data.set_total_rows(result._totalRows);
        data.set_current_page(result._currentPage);
        data.set_total_pages(result._totalPages);
        data.set_page_size(result._pageSize);
        // 每一行按列顺序写入字符串。协议中 SQL NULL 和空字符串都会显示为空串。
        for (const ResultRow& row : result._data._rows) {
            chat2Data::DatabaseService::Row& output = *data.add_rows();
            for (const PreparedParam& cell : row) {
                output.add_cells(cell.asString());
            }
        }
        //3.表头、分页信息和当前页数据都填完后才标记成功
        response->set_error_code(0);
    } catch (const chat2Data::Chat2DataException& error) {
        setError(*response, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("数据库 RPC 未分类异常: requestId={}, reason={}", request->request_id(), error.what());
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    } catch (...) {
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    }
}

void DBServiceImpl::ExecuteSQL(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::ExecuteSQLRequest* request,
        chat2Data::DatabaseService::ExecuteSQLResponse* response,
        google::protobuf::Closure* done) {
    //1.清空行数据和影响行数，防止这次修改操作带回上一次查询的结果
    brpc::ClosureGuard doneGuard(done);
    (void)controller;
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.由业务层解析 SQL，同时返回操作类型。查询没有命中任何行时，isQuery 仍为 true
        const std::string userId = _business->resolveUserId(request->session_id(), request->request_id());
        bool isQuery = false;
        const QueryResult result = _business->executeSQL(request->db_connect_id(), request->sql(), isQuery, userId);
        response->set_is_query(isQuery);
        // 驱动用 64 位无符号整数统计影响行数。协议字段较窄，直接转换可能让大数变成负数。
        if (result._affectedRows > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_UNSUPPORTED_VALUE);
        }
        response->set_affected_rows(static_cast<int>(result._affectedRows));
        // 依次填写列名、类型和每行的值。三个列表按列位置对应，不能分别调整顺序。
        for (const std::string& column : result._columnNames) {
            response->add_columns(column);
        }
        for (const std::string& type : result._columnTypes) {
            response->add_column_types(type);
        }
        for (const ResultRow& row : result._rows) {
            chat2Data::DatabaseService::Row& output = *response->add_rows();
            for (const PreparedParam& cell : row) {
                output.add_cells(cell.asString());
            }
        }
        //3.结果转换完成后返回成功。转换异常时清空响应字段，不会撤销已执行的 SQL
        response->set_error_code(0);
    } catch (const chat2Data::Chat2DataException& error) {
        setError(*response, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("数据库 RPC 未分类异常: requestId={}, reason={}", request->request_id(), error.what());
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    } catch (...) {
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    }
}

void DBServiceImpl::GetConnTempTables(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::GetConnTempTablesRequest* request,
        chat2Data::DatabaseService::GetConnTempTablesResponse* response,
        google::protobuf::Closure* done) {
    //1.先清空旧的副表列表和修改标记，避免沿用上一次查询的状态
    brpc::ClosureGuard doneGuard(done);
    (void)controller;
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.获取当前连接的副表。共享 Excel 连接提供用户身份时，业务层会按创建者筛选
        const std::string userId = _business->resolveUserId(request->session_id(), request->request_id());
        const std::vector<std::string> tables = _business->getConnTempTables(request->db_connect_id(), userId);
        for (const std::string& table : tables) {
            response->add_temp_tables(table);
        }
        // 用实际返回的列表计算标记，保证标记与当前用户能看到的副表一致。
        response->set_has_temp_tables(!tables.empty());
        //3.没有副表时也返回成功，表示查询完成且列表为空
        response->set_error_code(0);
    } catch (const chat2Data::Chat2DataException& error) {
        setError(*response, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("数据库 RPC 未分类异常: requestId={}, reason={}", request->request_id(), error.what());
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    } catch (...) {
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    }
}

void DBServiceImpl::GetTableStruct(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::GetTableStructRequest* request,
        chat2Data::DatabaseService::GetTableStructResponse* response,
        google::protobuf::Closure* done) {
    //1.清空旧的建表语句，保留本次请求 ID
    brpc::ClosureGuard doneGuard(done);
    (void)controller;
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.按连接和表名读取建表语句，模型可以从中了解列类型、主键和约束
        const std::string userId = _business->resolveUserId(request->session_id(), request->request_id());
        response->set_table_struct(_business->getTableStruct(request->db_connect_id(), request->table_name(), userId));
        //3.读取定义成功后才返回，找不到表时保留业务错误
        response->set_error_code(0);
    } catch (const chat2Data::Chat2DataException& error) {
        setError(*response, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("数据库 RPC 未分类异常: requestId={}, reason={}", request->request_id(), error.what());
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    } catch (...) {
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    }
}

void DBServiceImpl::GetSampleData(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::GetSampleDataRequest* request,
        chat2Data::DatabaseService::GetSampleDataResponse* response,
        google::protobuf::Closure* done) {
    //1.初始化采样响应，避免查询失败时保留其他表的样本
    brpc::ClosureGuard doneGuard(done);
    (void)controller;
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.把采样条数交给业务层处理，直接返回它生成的 JSON，保留数值、布尔值和 null
        const std::string userId = _business->resolveUserId(request->session_id(), request->request_id());
        response->set_sample_data(_business->getSampleData(request->db_connect_id(), request->table_name(),
            request->limit(), userId));
        //3.只有采样和 JSON 转换都完成才返回成功
        response->set_error_code(0);
    } catch (const chat2Data::Chat2DataException& error) {
        setError(*response, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("数据库 RPC 未分类异常: requestId={}, reason={}", request->request_id(), error.what());
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    } catch (...) {
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    }
}

void DBServiceImpl::ImportExcelData(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::ImportExcelDataRequest* request,
        chat2Data::DatabaseService::ImportExcelDataResponse* response,
        google::protobuf::Closure* done) {
    //1.先清空导入结果，避免失败时把旧表名和行数返回给文件服务
    brpc::ClosureGuard doneGuard(done);
    (void)controller;
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.将解析后的工作表交给业务层建表并分批写入，RPC 层无需逐个转换单元格
        const std::string userId = _business->resolveUserId(request->session_id(), request->request_id());
        const int imported = _business->importExcelData(request->db_connect_id(), request->table_name(),
            request->worksheet_data(), userId);
        response->mutable_result()->set_table_name(request->table_name());
        response->mutable_result()->set_imported_rows(imported);
        //3.事务提交成功后，文件服务才能使用响应里的表名和导入行数
        response->set_error_code(0);
    } catch (const chat2Data::Chat2DataException& error) {
        setError(*response, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("数据库 RPC 未分类异常: requestId={}, reason={}", request->request_id(), error.what());
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    } catch (...) {
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    }
}

void DBServiceImpl::DropTableExcel(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::DropTableExcelRequest* request,
        chat2Data::DatabaseService::DropTableExcelResponse* response,
        google::protobuf::Closure* done) {
    //1.每次删除都重新统计结果，避免混入上一次失败的表名
    brpc::ClosureGuard doneGuard(done);
    (void)controller;
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.把协议中的表名列表交给业务层逐张删除。某张表失败时，其他表仍可能已经删除成功
        const std::string userId = _business->resolveUserId(request->session_id(), request->request_id());
        const std::vector<std::string> tables(request->table_names().begin(), request->table_names().end());
        *response->mutable_result() = _business->dropTableExcel(request->db_connect_id(), tables, userId);
        // setError() 会清空整个结果。这里直接设置错误码，保留成功和失败的表名，供文件服务选择重试范围。
        if (response->result().failed_tables_size() != 0) {
            response->set_error_code(static_cast<int>(chat2Data::ErrorCode::DB_CLEANUP_ERROR));
            response->set_error_msg(chat2Data::error2String(chat2Data::ErrorCode::DB_CLEANUP_ERROR));
            return;
        }
        //3.失败列表为空才表示这批表已全部处理成功
        response->set_error_code(0);
    } catch (const chat2Data::Chat2DataException& error) {
        setError(*response, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("数据库 RPC 未分类异常: requestId={}, reason={}", request->request_id(), error.what());
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    } catch (...) {
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    }
}

void DBServiceImpl::DeleteUserAllConn(google::protobuf::RpcController* controller,
        const chat2Data::DatabaseService::DeleteUserAllConnRequest* request,
        chat2Data::DatabaseService::DeleteUserAllConnResponse* response,
        google::protobuf::Closure* done) {
    //1.保留退出请求 ID，方便用户服务核对本次清理是否完成
    brpc::ClosureGuard doneGuard(done);
    (void)controller;
    response->Clear();
    response->set_request_id(request->request_id());
    try {
        //2.用户服务已确定退出者，按用户 ID 回收普通连接和该用户在共享 Excel 连接中的副表
        _business->deleteUserAllConn(request->user_id());
        //3.清理失败时返回错误，让用户服务保留重试机会
        response->set_error_code(0);
    } catch (const chat2Data::Chat2DataException& error) {
        setError(*response, error.getErrorCode());
    } catch (const std::exception& error) {
        ERR("数据库 RPC 未分类异常: requestId={}, reason={}", request->request_id(), error.what());
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    } catch (...) {
        setError(*response, chat2Data::ErrorCode::DB_BUSINESS_ERROR);
    }
}

}  // namespace databaseService
