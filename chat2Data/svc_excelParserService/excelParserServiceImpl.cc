#include <utility>
#include <vector>

#include <bite_scaffold/log.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>

#include "errorHandler.h"
#include "excelParserBusiness.h"
#include "excelParserServiceImpl.h"

namespace excelParserService {

ExcelParserServiceImpl::ExcelParserServiceImpl(std::shared_ptr<ExcelParserBusiness> business)
    : _excelParserBusiness(std::move(business)) {
    if (!_excelParserBusiness) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::EXCEL_INVALID_ARGUMENT);
    }
}

ExcelParserServiceImpl::~ExcelParserServiceImpl() = default;

void ExcelParserServiceImpl::GetWorksheets(google::protobuf::RpcController*,
    const chat2Data::excelParseService::GetWorksheetsRequest* request,
    chat2Data::excelParseService::GetWorksheetsResponse* response, google::protobuf::Closure* done) {
    //1.全部路径完成回调；清除旧响应，再回显本次请求 ID
    brpc::ClosureGuard doneGuard(done);
    response->Clear();
    response->set_request_id(request->request_id());
    chat2Data::ErrorCode errorCode = chat2Data::ErrorCode::SUCCESS;
    try {
        //2.不重复校验业务参数，直接调用业务对象获取完整结果
        auto worksheetNames = _excelParserBusiness->getWorksheets(request->fdfs_file_id());
        for (auto& name : worksheetNames) {
            *response->add_worksheets() = std::move(name);
        }
    } catch (const chat2Data::Chat2DataException& error) {
        errorCode = error.getErrorCode();
    } catch (...) {
        errorCode = chat2Data::ErrorCode::EXCEL_BUSINESS_ERROR;
    }

    //3.统一转换错误并清理部分结果，日志不输出用户表数据
    response->set_error_code(static_cast<int>(errorCode));
    if (errorCode != chat2Data::ErrorCode::SUCCESS) {
        response->clear_worksheets();
        response->set_error_msg(chat2Data::error2String(errorCode));
        WRN("工作表列表 RPC 失败: requestId={}, errorCode={}", request->request_id(), static_cast<int>(errorCode));
    } else {
        INF("工作表列表 RPC 完成: requestId={}, count={}", request->request_id(), response->worksheets_size());
    }
}

void ExcelParserServiceImpl::ParseExcel(google::protobuf::RpcController* controller,
    const chat2Data::excelParseService::ParseExcelRequest* request,
    chat2Data::excelParseService::ParseExcelResponse* response, google::protobuf::Closure* done) {
    //1.初始化响应并管理回调，响应对象复用时不保留上次错误或数据
    brpc::ClosureGuard doneGuard(done);
    response->Clear();
    response->set_request_id(request->request_id());
    chat2Data::ErrorCode errorCode = chat2Data::ErrorCode::SUCCESS;
    try {
        //2.只做协议转换，空列表语义和参数检查交给业务调用链
        const std::vector<std::string> names(request->worksheets().begin(), request->worksheets().end());
        auto worksheets = _excelParserBusiness->parseExcel(request->fdfs_file_id(), names);
        for (auto& worksheet : worksheets) {
            // Swap 将已完成的 Proto 数据交给响应，不再复制整张工作表。
            response->add_worksheets()->Swap(&worksheet);
        }
    } catch (const chat2Data::Chat2DataException& error) {
        errorCode = error.getErrorCode();
    } catch (...) {
        errorCode = chat2Data::ErrorCode::EXCEL_BUSINESS_ERROR;
    }

    //3.工作表全部成功才返回结果，失败时仅保留请求 ID 与错误字段
    response->set_error_code(static_cast<int>(errorCode));
    if (errorCode != chat2Data::ErrorCode::SUCCESS) {
        response->clear_worksheets();
        response->set_error_msg(chat2Data::error2String(errorCode));
        WRN("Excel 解析 RPC 失败: requestId={}, errorCode={}", request->request_id(), static_cast<int>(errorCode));
    } else {
        // 工作簿解压后每个单元格都携带类型，整表响应可能超过接收端的消息上限。
        // 仅压缩内部 brpc 二进制响应，HTTP 接口仍由框架按原协议处理。
        brpc::Controller* rpc = dynamic_cast<brpc::Controller*>(controller);
        if (rpc && rpc->request_protocol() == brpc::PROTOCOL_BAIDU_STD) {
            rpc->set_response_compress_type(brpc::COMPRESS_TYPE_SNAPPY);
        }
        INF("Excel 解析 RPC 完成: requestId={}, count={}, bytes={}", request->request_id(),
            response->worksheets_size(), response->ByteSizeLong());
    }
}

}  // namespace excelParserService
