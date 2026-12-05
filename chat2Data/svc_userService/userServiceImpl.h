#pragma once

#include <memory>

#include "userService.pb.h"

namespace userService {

class UserBusiness;

class UserServiceImpl : public chat2Data::userService::UserService {
public:
    /**
     * @brief 保存外部创建的业务对象，不在 RPC 层构造数据库、缓存或会话管理器。
     * @param userBusiness 非空用户业务对象，服务通过 shared_ptr 保证其调用期间存活。
     * @throws chat2Data::Chat2DataException 业务对象为空时报告 USER_INVALID_ARGUMENT。
     */
    explicit UserServiceImpl(std::shared_ptr<UserBusiness> userBusiness);

    /**
     * @brief 释放本服务持有的业务对象引用，调用方须先停止并等待所有 RPC 调用结束。
     */
    ~UserServiceImpl() override;

    // 所有 RPC 均回显 request_id；请求和响应指针由框架保证非空且在调用期间有效。
    // ClosureGuard 在所有返回和异常分支调用一次 done；done 允许为空，便于同步调用。
    // 请求字段直接交给业务接口，复用 UserBusiness 入口的参数检查；RPC 不重复校验。
    // request_id 只回显，不参与业务校验。
    // 成功仅设置 SUCCESS，不写成功描述；业务异常转换为原错误码，其他异常转换为 USER_BUSINESS_ERROR。

    /**
     * @brief 校验昵称格式并检查唯一性。
     * @param controller 框架控制器，业务错误通过响应表达，允许为空。
     * @param request 协议请求，字段约束同对应业务接口。
     * @param response 协议响应，失败时只保留请求 ID、错误码和错误描述。
     * @param done 完成回调，由本方法作用域内的 ClosureGuard 管理，不转交业务层。
     */
    void ValidNickname(google::protobuf::RpcController* controller,
                       const chat2Data::userService::ValidNicknameRequest* request,
                       chat2Data::userService::ValidNicknameResponse* response,
                       google::protobuf::Closure* done) override;

    /**
     * @brief 校验邮箱格式并检查唯一性。
     * @param controller 框架控制器，业务错误通过响应表达，允许为空。
     * @param request 协议请求，字段约束同对应业务接口。
     * @param response 协议响应，失败时只保留请求 ID、错误码和错误描述。
     * @param done 完成回调，由本方法作用域内的 ClosureGuard 管理，不转交业务层。
     */
    void ValidEmail(google::protobuf::RpcController* controller,
                    const chat2Data::userService::ValidEmailRequest* request,
                    chat2Data::userService::ValidEmailResponse* response,
                    google::protobuf::Closure* done) override;

    /**
     * @brief 注册用户，响应不附加用户 ID。
     * @param controller 框架控制器，业务错误通过响应表达，允许为空。
     * @param request 协议请求，字段约束同对应业务接口。
     * @param response 协议响应，失败时只保留请求 ID、错误码和错误描述。
     * @param done 完成回调，由本方法作用域内的 ClosureGuard 管理，不转交业务层。
     */
    void UserRegister(google::protobuf::RpcController* controller,
                      const chat2Data::userService::UserRegisterRequest* request,
                      chat2Data::userService::UserRegisterResponse* response,
                      google::protobuf::Closure* done) override;

    /**
     * @brief 使用已有会话恢复登录，不生成新会话。
     * @param controller 框架控制器，业务错误通过响应表达，允许为空。
     * @param request 协议请求，字段约束同对应业务接口。
     * @param response 协议响应，失败时只保留请求 ID、错误码和错误描述。
     * @param done 完成回调，由本方法作用域内的 ClosureGuard 管理，不转交业务层。
     */
    void SessionLogin(google::protobuf::RpcController* controller,
                      const chat2Data::userService::SessionLoginRequest* request,
                      chat2Data::userService::SessionLoginResponse* response,
                      google::protobuf::Closure* done) override;

    /**
     * @brief 通过昵称或邮箱及密码登录。
     * @param controller 框架控制器，业务错误通过响应表达，允许为空。
     * @param request 协议请求，字段约束同对应业务接口。
     * @param response 协议响应，失败时只保留请求 ID、错误码和错误描述。
     * @param done 完成回调，由本方法作用域内的 ClosureGuard 管理，不转交业务层。
     */
    void PasswdLogin(google::protobuf::RpcController* controller,
                     const chat2Data::userService::PasswdLoginRequest* request,
                     chat2Data::userService::PasswdLoginResponse* response,
                     google::protobuf::Closure* done) override;

    /**
     * @brief 生成验证码记录，返回记录 ID，邮件发送沿用业务层边界。
     * @param controller 框架控制器，业务错误通过响应表达，允许为空。
     * @param request 协议请求，字段约束同对应业务接口。
     * @param response 协议响应，失败时只保留请求 ID、错误码和错误描述。
     * @param done 完成回调，由本方法作用域内的 ClosureGuard 管理，不转交业务层。
     */
    void GetCode(google::protobuf::RpcController* controller,
                 const chat2Data::userService::GetCodeRequest* request,
                 chat2Data::userService::GetCodeResponse* response,
                 google::protobuf::Closure* done) override;

    /**
     * @brief 使用邮箱绑定的验证码登录。
     * @param controller 框架控制器，业务错误通过响应表达，允许为空。
     * @param request 协议请求，字段约束同对应业务接口。
     * @param response 协议响应，失败时只保留请求 ID、错误码和错误描述。
     * @param done 完成回调，由本方法作用域内的 ClosureGuard 管理，不转交业务层。
     */
    void VcodeLogin(google::protobuf::RpcController* controller,
                    const chat2Data::userService::VcodeLoginRequest* request,
                    chat2Data::userService::VcodeLoginResponse* response,
                    google::protobuf::Closure* done) override;

    /**
     * @brief 退出指定会话，允许重复退出。
     * @param controller 框架控制器，业务错误通过响应表达，允许为空。
     * @param request 协议请求，字段约束同对应业务接口。
     * @param response 协议响应，失败时只保留请求 ID、错误码和错误描述。
     * @param done 完成回调，由本方法作用域内的 ClosureGuard 管理，不转交业务层。
     */
    void Logout(google::protobuf::RpcController* controller,
                const chat2Data::userService::LogoutRequest* request,
                chat2Data::userService::LogoutResponse* response,
                google::protobuf::Closure* done) override;

    /**
     * @brief 获取当前会话所属用户的公开信息。
     * @param controller 框架控制器，业务错误通过响应表达，允许为空。
     * @param request 协议请求，字段约束同对应业务接口；GetUserInfo 的 user_id 允许为空。
     * @param response 协议响应，失败时只保留请求 ID、错误码和错误描述。
     * @param done 完成回调，由本方法作用域内的 ClosureGuard 管理，不转交业务层。
     */
    void GetUserInfo(google::protobuf::RpcController* controller,
                     const chat2Data::userService::GetUserInfoRequest* request,
                     chat2Data::userService::GetUserInfoResponse* response,
                     google::protobuf::Closure* done) override;

    /**
     * @brief 检查会话有效性，有效时返回所属用户 ID。
     * @param controller 框架控制器，业务错误通过响应表达，允许为空。
     * @param request 协议请求，字段约束同对应业务接口。
     * @param response 协议响应，失败时只保留请求 ID、错误码和错误描述。
     * @param done 完成回调，由本方法作用域内的 ClosureGuard 管理，不转交业务层。
     */
    void IsSessionValid(google::protobuf::RpcController* controller,
                        const chat2Data::userService::IsSessionValidRequest* request,
                        chat2Data::userService::IsSessionValidResponse* response,
                        google::protobuf::Closure* done) override;

private:
    std::shared_ptr<UserBusiness> _userBusiness;  // 外部构造的用户业务对象，供全部 RPC 共用。
};

}  // namespace userService
