#pragma once

#include <memory>

#include "excelParseService.pb.h"

namespace excelParserService {

class ExcelParserBusiness;

class ExcelParserServiceImpl : public chat2Data::excelParseService::ExcelParserService {
public:
    /** @brief 保存非空业务对象；空依赖抛出 EXCEL_INVALID_ARGUMENT，不搭建 RPC 服务器。 */
    explicit ExcelParserServiceImpl(std::shared_ptr<ExcelParserBusiness> business);
    /** @brief 在全部在途 RPC 完成后释放业务引用。 */
    ~ExcelParserServiceImpl() override;

    // 指针仅按 Proto 固定签名借用，不持有或释放；框架保证请求和响应非空。
    // request_id 原样回显；done 允许为空，ClosureGuard 在全部路径恰好完成一次。
    // ID 和内容由业务层校验，工作表名称由解析器校验；失败清空结果，成功时 error_msg 为空。

    /** @brief 返回 worksheet 名称；项目异常保留错误码，未知异常转为 EXCEL_BUSINESS_ERROR。 */
    void GetWorksheets(google::protobuf::RpcController* controller,
                       const chat2Data::excelParseService::GetWorksheetsRequest* request,
                       chat2Data::excelParseService::GetWorksheetsResponse* response,
                       google::protobuf::Closure* done) override;
    /** @brief 返回结构化工作表；整次失败不返回部分数据，异常不越过 RPC 边界。 */
    void ParseExcel(google::protobuf::RpcController* controller,
                    const chat2Data::excelParseService::ParseExcelRequest* request,
                    chat2Data::excelParseService::ParseExcelResponse* response,
                    google::protobuf::Closure* done) override;

private:
    std::shared_ptr<ExcelParserBusiness> _excelParserBusiness;  // 外部构建的业务实例，覆盖所有 RPC 调用。
};

}  // namespace excelParserService
