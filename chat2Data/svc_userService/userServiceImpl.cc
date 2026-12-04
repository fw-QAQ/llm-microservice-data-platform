#include <cstdint>
#include <utility>

#include <bite_scaffold/log.h>
#include <brpc/closure_guard.h>

#include "errorHandler.h"
#include "userBusiness.h"
#include "userServiceImpl.h"

namespace userService {
namespace {

// 各 RPC 共用错误封装；清除旧结果后保留本次请求 ID，避免失败响应携带成功数据。
template <typename Response>
void setError(Response* response, chat2Data::ErrorCode errorCode) {
    const auto requestId = response->request_id();
    response->Clear();
    response->set_request_id(requestId);
    response->set_error_code(static_cast<std::int32_t>(errorCode));
    response->set_error_msg(chat2Data::error2String(errorCode));
    WRN("用户RPC失败: response={}, errorCode={}, reason={}",
        Response::descriptor()->name(), static_cast<int>(errorCode), response->error_msg());
}

}  // namespace

UserServiceImpl::UserServiceImpl(std::shared_ptr<UserBusiness> userBusiness)
    : _userBusiness(std::move(userBusiness)) {
    if (!_userBusiness) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }
}

UserServiceImpl::~UserServiceImpl() = default;

void UserServiceImpl::ValidNickname(google::protobuf::RpcController*,
                                    const chat2Data::userService::ValidNicknameRequest* request,
                                    chat2Data::userService::ValidNicknameResponse* response,
                                    google::protobuf::Closure* done) {
    //1.管理完成回调；提前返回或业务抛出异常时仍由析构触发 done->Run()，只执行一次
    brpc::ClosureGuard doneGuard(done);

    //2.解析参数并初始化本次响应，避免复用响应对象时残留旧错误或结果
    response->Clear();
    response->set_request_id(request->request_id());
    const auto& nickname = request->nickname();
    if (nickname.empty()) {
        setError(response, chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        return;
    }

    try {
        //3.调用业务层，详细格式校验和数据操作由既有业务接口完成
        const bool isUnique = _userBusiness->isNicknameUnique(nickname);

        //4.已占用返回业务错误，唯一时只设置成功码
        if (!isUnique) {
            setError(response, chat2Data::ErrorCode::USER_NICKNAME_EXISTS);
            return;
        }
        response->set_error_code(static_cast<std::int32_t>(chat2Data::ErrorCode::SUCCESS));
        INF("用户RPC完成: method={}", "ValidNickname");
    } catch (const chat2Data::Chat2DataException& error) {
        //5.已知业务异常按原错误码返回，成功结果统一清除
        setError(response, error.getErrorCode());
    } catch (...) {
        //6.其余异常同样转换为失败响应，不让异常越过 RPC 边界或泄露内部异常正文
        setError(response, chat2Data::ErrorCode::USER_BUSINESS_ERROR);
    }
}

void UserServiceImpl::ValidEmail(google::protobuf::RpcController*,
                                 const chat2Data::userService::ValidEmailRequest* request,
                                 chat2Data::userService::ValidEmailResponse* response,
                                 google::protobuf::Closure* done) {
    //1.管理完成回调；提前返回或业务抛出异常时仍由析构触发 done->Run()，只执行一次
    brpc::ClosureGuard doneGuard(done);

    //2.解析参数并初始化本次响应，避免复用响应对象时残留旧错误或结果
    response->Clear();
    response->set_request_id(request->request_id());
    const auto& email = request->email();
    if (email.empty()) {
        setError(response, chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        return;
    }

    try {
        //3.调用业务层，详细格式校验和数据操作由既有业务接口完成
        const bool isUnique = _userBusiness->isEmailUnique(email);

        //4.已占用返回业务错误，唯一时只设置成功码
        if (!isUnique) {
            setError(response, chat2Data::ErrorCode::USER_EMAIL_EXISTS);
            return;
        }
        response->set_error_code(static_cast<std::int32_t>(chat2Data::ErrorCode::SUCCESS));
        INF("用户RPC完成: method={}", "ValidEmail");
    } catch (const chat2Data::Chat2DataException& error) {
        //5.已知业务异常按原错误码返回，成功结果统一清除
        setError(response, error.getErrorCode());
    } catch (...) {
        //6.其余异常同样转换为失败响应，不让异常越过 RPC 边界或泄露内部异常正文
        setError(response, chat2Data::ErrorCode::USER_BUSINESS_ERROR);
    }
}

void UserServiceImpl::UserRegister(google::protobuf::RpcController*,
                                   const chat2Data::userService::UserRegisterRequest* request,
                                   chat2Data::userService::UserRegisterResponse* response,
                                   google::protobuf::Closure* done) {
    //1.管理完成回调；提前返回或业务抛出异常时仍由析构触发 done->Run()，只执行一次
    brpc::ClosureGuard doneGuard(done);

    //2.解析参数并初始化本次响应，避免复用响应对象时残留旧错误或结果
    response->Clear();
    response->set_request_id(request->request_id());
    const auto& nickname = request->nickname();
    const auto& password = request->password();
    const auto& email = request->email();
    if (nickname.empty() || password.empty() || email.empty()) {
        setError(response, chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        return;
    }

    try {
        //3.调用业务层，详细格式校验和数据操作由既有业务接口完成
        const auto userId = _userBusiness->registerUser(nickname, password, email);
        if (userId.empty()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_BUSINESS_ERROR);
        }

        //4.注册协议没有业务结果字段，只设置成功码
        response->set_error_code(static_cast<std::int32_t>(chat2Data::ErrorCode::SUCCESS));
        INF("用户RPC完成: method={}", "UserRegister");
    } catch (const chat2Data::Chat2DataException& error) {
        //5.已知业务异常按原错误码返回，成功结果统一清除
        setError(response, error.getErrorCode());
    } catch (...) {
        //6.其余异常同样转换为失败响应，不让异常越过 RPC 边界或泄露内部异常正文
        setError(response, chat2Data::ErrorCode::USER_BUSINESS_ERROR);
    }
}

void UserServiceImpl::SessionLogin(google::protobuf::RpcController*,
                                   const chat2Data::userService::SessionLoginRequest* request,
                                   chat2Data::userService::SessionLoginResponse* response,
                                   google::protobuf::Closure* done) {
    //1.管理完成回调；提前返回或业务抛出异常时仍由析构触发 done->Run()，只执行一次
    brpc::ClosureGuard doneGuard(done);

    //2.解析参数并初始化本次响应，避免复用响应对象时残留旧错误或结果
    response->Clear();
    response->set_request_id(request->request_id());
    const auto& sessionId = request->session_id();
    if (sessionId.empty()) {
        setError(response, chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        return;
    }

    try {
        //3.调用业务层，详细格式校验和数据操作由既有业务接口完成
        _userBusiness->sessionLogin(sessionId);

        //4.业务正常返回即登录成功，协议不包含新会话字段
        response->set_error_code(static_cast<std::int32_t>(chat2Data::ErrorCode::SUCCESS));
        INF("用户RPC完成: method={}", "SessionLogin");
    } catch (const chat2Data::Chat2DataException& error) {
        //5.已知业务异常按原错误码返回，成功结果统一清除
        setError(response, error.getErrorCode());
    } catch (...) {
        //6.其余异常同样转换为失败响应，不让异常越过 RPC 边界或泄露内部异常正文
        setError(response, chat2Data::ErrorCode::USER_BUSINESS_ERROR);
    }
}

void UserServiceImpl::PasswdLogin(google::protobuf::RpcController*,
                                  const chat2Data::userService::PasswdLoginRequest* request,
                                  chat2Data::userService::PasswdLoginResponse* response,
                                  google::protobuf::Closure* done) {
    //1.管理完成回调；提前返回或业务抛出异常时仍由析构触发 done->Run()，只执行一次
    brpc::ClosureGuard doneGuard(done);

    //2.解析参数并初始化本次响应，避免复用响应对象时残留旧错误或结果
    response->Clear();
    response->set_request_id(request->request_id());
    const auto& username = request->username();
    const auto& password = request->password();
    if (username.empty() || password.empty()) {
        setError(response, chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        return;
    }

    try {
        //3.调用业务层，详细格式校验和数据操作由既有业务接口完成
        const auto sessionId = _userBusiness->passwordLogin(username, password);
        if (sessionId.empty()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_BUSINESS_ERROR);
        }

        //4.仅填充协议规定的 result.session_id
        response->mutable_result()->set_session_id(sessionId);
        response->set_error_code(static_cast<std::int32_t>(chat2Data::ErrorCode::SUCCESS));
        INF("用户RPC完成: method={}", "PasswdLogin");
    } catch (const chat2Data::Chat2DataException& error) {
        //5.已知业务异常按原错误码返回，成功结果统一清除
        setError(response, error.getErrorCode());
    } catch (...) {
        //6.其余异常同样转换为失败响应，不让异常越过 RPC 边界或泄露内部异常正文
        setError(response, chat2Data::ErrorCode::USER_BUSINESS_ERROR);
    }
}

void UserServiceImpl::GetCode(google::protobuf::RpcController*,
                              const chat2Data::userService::GetCodeRequest* request,
                              chat2Data::userService::GetCodeResponse* response,
                              google::protobuf::Closure* done) {
    //1.管理完成回调；提前返回或业务抛出异常时仍由析构触发 done->Run()，只执行一次
    brpc::ClosureGuard doneGuard(done);

    //2.解析参数并初始化本次响应，避免复用响应对象时残留旧错误或结果
    response->Clear();
    response->set_request_id(request->request_id());
    const auto& email = request->email();
    if (email.empty()) {
        setError(response, chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        return;
    }

    try {
        //3.调用业务层，详细格式校验和数据操作由既有业务接口完成
        const auto codeId = _userBusiness->getVerifyCode(email);
        if (codeId.empty()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_BUSINESS_ERROR);
        }

        //4.仅返回验证码 ID，不返回验证码正文
        response->mutable_result()->set_code_id(codeId);
        response->set_error_code(static_cast<std::int32_t>(chat2Data::ErrorCode::SUCCESS));
        INF("用户RPC完成: method={}", "GetCode");
    } catch (const chat2Data::Chat2DataException& error) {
        //5.已知业务异常按原错误码返回，成功结果统一清除
        setError(response, error.getErrorCode());
    } catch (...) {
        //6.其余异常同样转换为失败响应，不让异常越过 RPC 边界或泄露内部异常正文
        setError(response, chat2Data::ErrorCode::USER_BUSINESS_ERROR);
    }
}

void UserServiceImpl::VcodeLogin(google::protobuf::RpcController*,
                                 const chat2Data::userService::VcodeLoginRequest* request,
                                 chat2Data::userService::VcodeLoginResponse* response,
                                 google::protobuf::Closure* done) {
    //1.管理完成回调；提前返回或业务抛出异常时仍由析构触发 done->Run()，只执行一次
    brpc::ClosureGuard doneGuard(done);

    //2.解析参数并初始化本次响应，避免复用响应对象时残留旧错误或结果
    response->Clear();
    response->set_request_id(request->request_id());
    const auto& email = request->email();
    const auto& verifyCode = request->verify_code();
    const auto& codeId = request->code_id();
    if (email.empty() || verifyCode.empty() || codeId.empty()) {
        setError(response, chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        return;
    }

    try {
        //3.调用业务层，详细格式校验和数据操作由既有业务接口完成
        const auto sessionId = _userBusiness->verifyCodeLogin(email, verifyCode, codeId);
        if (sessionId.empty()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_BUSINESS_ERROR);
        }

        //4.仅填充协议规定的 result.session_id
        response->mutable_result()->set_session_id(sessionId);
        response->set_error_code(static_cast<std::int32_t>(chat2Data::ErrorCode::SUCCESS));
        INF("用户RPC完成: method={}", "VcodeLogin");
    } catch (const chat2Data::Chat2DataException& error) {
        //5.已知业务异常按原错误码返回，成功结果统一清除
        setError(response, error.getErrorCode());
    } catch (...) {
        //6.其余异常同样转换为失败响应，不让异常越过 RPC 边界或泄露内部异常正文
        setError(response, chat2Data::ErrorCode::USER_BUSINESS_ERROR);
    }
}

void UserServiceImpl::Logout(google::protobuf::RpcController*,
                             const chat2Data::userService::LogoutRequest* request,
                             chat2Data::userService::LogoutResponse* response,
                             google::protobuf::Closure* done) {
    //1.管理完成回调；提前返回或业务抛出异常时仍由析构触发 done->Run()，只执行一次
    brpc::ClosureGuard doneGuard(done);

    //2.解析参数并初始化本次响应，避免复用响应对象时残留旧错误或结果
    response->Clear();
    response->set_request_id(request->request_id());
    const auto& sessionId = request->session_id();
    if (sessionId.empty()) {
        setError(response, chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        return;
    }

    try {
        //3.调用业务层，详细格式校验和数据操作由既有业务接口完成
        _userBusiness->logout(sessionId);

        //4.业务正常返回即退出成功，无额外结果字段
        response->set_error_code(static_cast<std::int32_t>(chat2Data::ErrorCode::SUCCESS));
        INF("用户RPC完成: method={}", "Logout");
    } catch (const chat2Data::Chat2DataException& error) {
        //5.已知业务异常按原错误码返回，成功结果统一清除
        setError(response, error.getErrorCode());
    } catch (...) {
        //6.其余异常同样转换为失败响应，不让异常越过 RPC 边界或泄露内部异常正文
        setError(response, chat2Data::ErrorCode::USER_BUSINESS_ERROR);
    }
}

void UserServiceImpl::GetUserInfo(google::protobuf::RpcController*,
                                  const chat2Data::userService::GetUserInfoRequest* request,
                                  chat2Data::userService::GetUserInfoResponse* response,
                                  google::protobuf::Closure* done) {
    //1.管理完成回调；提前返回或业务抛出异常时仍由析构触发 done->Run()，只执行一次
    brpc::ClosureGuard doneGuard(done);

    //2.解析参数并初始化本次响应，避免复用响应对象时残留旧错误或结果
    response->Clear();
    response->set_request_id(request->request_id());
    const auto& sessionId = request->session_id();
    const auto& userId = request->user_id();
    if (sessionId.empty()) {
        setError(response, chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        return;
    }

    try {
        //3.调用业务层，详细格式校验和数据操作由既有业务接口完成
        const auto userInfo = _userBusiness->getUserInfo(sessionId, userId);
        if (userInfo._userId.empty()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_BUSINESS_ERROR);
        }

        //4.仅返回公开资料，不将内部密码结果或在线状态写入响应
        auto* resultUserInfo = response->mutable_result()->mutable_user_info();
        resultUserInfo->set_user_id(userInfo._userId);
        resultUserInfo->set_nickname(userInfo._nickname);
        resultUserInfo->set_email(userInfo._email);
        response->set_error_code(static_cast<std::int32_t>(chat2Data::ErrorCode::SUCCESS));
        INF("用户RPC完成: method={}", "GetUserInfo");
    } catch (const chat2Data::Chat2DataException& error) {
        //5.已知业务异常按原错误码返回，成功结果统一清除
        setError(response, error.getErrorCode());
    } catch (...) {
        //6.其余异常同样转换为失败响应，不让异常越过 RPC 边界或泄露内部异常正文
        setError(response, chat2Data::ErrorCode::USER_BUSINESS_ERROR);
    }
}

void UserServiceImpl::IsSessionValid(google::protobuf::RpcController*,
                                     const chat2Data::userService::IsSessionValidRequest* request,
                                     chat2Data::userService::IsSessionValidResponse* response,
                                     google::protobuf::Closure* done) {
    //1.管理完成回调；提前返回或业务抛出异常时仍由析构触发 done->Run()，只执行一次
    brpc::ClosureGuard doneGuard(done);

    //2.解析参数并初始化本次响应，避免复用响应对象时残留旧错误或结果
    response->Clear();
    response->set_request_id(request->request_id());
    const auto& sessionId = request->session_id();
    if (sessionId.empty()) {
        setError(response, chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
        return;
    }

    try {
        //3.调用业务层，详细格式校验和数据操作由既有业务接口完成
        std::string userId;
        const bool isValid = _userBusiness->isSessionValid(sessionId, userId);
        if (isValid && userId.empty()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_BUSINESS_ERROR);
        }

        //4.检查完成返回成功码；会话不存在或用户离线属于 is_valid=false，后端异常才是处理失败
        response->set_is_valid(isValid);
        if (isValid) {
            response->set_user_id(userId);
        }
        response->set_error_code(static_cast<std::int32_t>(chat2Data::ErrorCode::SUCCESS));
        INF("用户RPC完成: method={}", "IsSessionValid");
    } catch (const chat2Data::Chat2DataException& error) {
        //5.已知业务异常按原错误码返回，成功结果统一清除
        setError(response, error.getErrorCode());
    } catch (...) {
        //6.其余异常同样转换为失败响应，不让异常越过 RPC 边界或泄露内部异常正文
        setError(response, chat2Data::ErrorCode::USER_BUSINESS_ERROR);
    }
}

}  // namespace userService
