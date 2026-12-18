#pragma once

#include <memory>
#include <optional>
#include <string>

#include "common.h"

namespace biterpc { class SvcChannels; }

namespace userService {

class SessionManager;
class UserData;
class VerifyCodeData;

class UserBusiness {
public:
    /**
     * @brief 注入业务依赖，构造时不创建数据层实例或启动服务。
     * @param sessionManager 非空会话管理器。
     * @param userData 非空用户数据层。
     * @param verifyCodeData 验证码数据层，获取验证码和验证码登录时必须注入；其他操作允许为空。
     * @param serviceChannels 获取验证码或启用退出清理时，用于取得通知服务和数据库服务的 RPC 信道。
     * @param notifyServiceName 通知服务在注册中心的服务名，须与监控配置一致，默认 NotifyService。
     * @param dbServiceName 退出清理服务名；空值用于独立业务，正式 main 配置 DataBaseService。
     */
    UserBusiness(std::shared_ptr<SessionManager> sessionManager, std::shared_ptr<UserData> userData,
                 std::shared_ptr<VerifyCodeData> verifyCodeData = nullptr,
                 std::shared_ptr<biterpc::SvcChannels> serviceChannels = nullptr,
                 const std::string& notifyServiceName = "NotifyService",
                 const std::string& dbServiceName = "");

    /**
     * @brief 校验昵称格式并检查是否可注册。
     * @param nickname 非空 UTF-8 昵称，最多 32 个码点，不能全为普通空格或包含 ASCII 控制字符。
     * @return 没有同名用户为 true，已占用为 false；查询结果按旁路缓存策略获取。
     * @throws chat2Data::Chat2DataException 格式不合法或数据访问失败，不以 false 代替参数/后端异常。
     */
    bool isNicknameUnique(const std::string& nickname);

    /**
     * @brief 校验邮箱基本结构并检查是否可注册。
     * @param email 最多 255 字节，恰好包含一个 @ 且两侧非空，不能包含普通空格或 ASCII 控制字符。
     * @return 没有相同邮箱为 true，已占用为 false；不会尝试验证该邮箱是否实际可投递。
     * @throws chat2Data::Chat2DataException 格式不合法或数据访问失败。
     */
    bool isEmailUnique(const std::string& email);

    /**
     * @brief 注册初始离线的用户，保存 bcrypt 密码结果并立即回填用户缓存。
     * @param nickname 符合昵称格式要求且未被占用的昵称。
     * @param password 非空原始密码，最多 72 字节，不能包含 NUL。
     * @param email 符合基本格式要求且未被占用的邮箱。
     * @return UUID 生成的新用户 ID；正常返回时 MySQL 记录及三个用户缓存入口均已写入。
     * @throws chat2Data::Chat2DataException 参数无效、预检查或数据库唯一约束冲突、哈希或数据访问失败。
     * @note 注册不创建会话。唯一性预检查后仍可能发生并发注册冲突，以数据库约束为最终依据。
     *       缓存回填失败时 MySQL 记录已提交，后端异常继续向上传播。
     */
    std::string registerUser(const std::string& nickname, const std::string& password, const std::string& email);

    /**
     * @brief 优先按昵称、其次按邮箱查询用户并校验密码，成功后创建会话并同步在线状态。
     * @param username 昵称或邮箱；昵称查询已命中时，密码错误不会再切换到同名邮箱账号。
     * @param password 非空原始密码，最多 72 字节，不能包含 NUL。
     * @return 新登录会话 ID。
     * @throws chat2Data::Chat2DataException 参数错误、用户名或密码不匹配、哈希格式损坏或后端操作失败。
     */
    std::string passwordLogin(const std::string& username, const std::string& password);

    /**
     * @brief 生成六位数字验证码并保存 Redis，再调用通知服务接收邮件任务；验证码五分钟过期。
     * @param email 符合基本格式的目标邮箱；生成阶段不要求邮箱已经注册。
     * @return 验证码记录 ID，返回前已保存成功且通知服务已接收任务；不代表 SMTP 已投递。
     * @throws chat2Data::Chat2DataException 邮箱或依赖无效、Redis 故障、无通知节点、RPC 失败或任务被拒绝。
     * @note 通知 RPC 超时为 2 秒，不自动重试；调用失败时已写入记录保留原有 TTL，不返回验证码 ID。
     */
    std::string getVerifyCode(const std::string& email);

    /**
     * @brief 校验邮箱绑定和五分钟有效期，原子消费验证码后为已注册用户创建登录会话。
     * @param email 验证码绑定的邮箱。 @param verifyCode 六位数字字符串，允许前导零。
     * @param codeId 获取验证码时返回的记录 ID。
     * @return 新会话 ID；用户在线状态已同步。
     * @throws chat2Data::Chat2DataException 参数无效、验证码失效/不匹配、用户不存在或后端操作失败。
     * @note 验证码删除成功后发生后端错误时，不恢复已删除记录，需要重新获取。
     */
    std::string verifyCodeLogin(const std::string& email, const std::string& verifyCode, const std::string& codeId);

    /**
     * @brief 通过已有会话找到用户并恢复 ONLINE 状态，更新 MySQL 后删除用户缓存。
     * @param sessionId 已有会话 ID；不创建新会话，与协议 SessionLoginResponse 无会话结果字段一致。
     * @throws chat2Data::Chat2DataException 会话不存在、用户不存在或后端操作失败。
     * @note isSessionValid 仍检查 ONLINE；本入口负责登录恢复，允许现存会话的用户初始为 OFFLINE。
     */
    void sessionLogin(const std::string& sessionId);

    /**
     * @brief 先清理用户数据库连接，再删除指定会话并同步在线状态，允许重复退出。
     * @param sessionId 待退出的登录会话 ID；按当前业务要求清理该用户全部数据库连接。
     * @note 数据库清理失败保留登录会话，用户可以重试退出；依赖服务名由构建器配置。
     * @throws chat2Data::Chat2DataException 参数或后端操作失败；缓存删除失败时数据库操作可能已提交。
     */
    void logout(const std::string& sessionId);

    /**
     * @brief 返回当前会话所属用户的公开信息，对应 GetUserInfoRequest 与 GetUserInfoResult。
     * @param sessionId 协议 session_id，必须对应现存会话。
     * @param userId 协议 user_id；为空时取会话所属用户，非空时必须与会话所属用户一致。
     * @return 对应 result.user_info 的 user_id、nickname、email 三个字段，不返回密码或在线状态。
     * @throws chat2Data::Chat2DataException 会话无效、跨用户访问、用户不存在或后端读取失败。
     * @note request_id 和 error_code/error_msg 由后续 RPC 层负责封装，业务层不生成协议外结果字段。
     */
    PublicUserInfo getUserInfo(const std::string& sessionId, const std::string& userId = "");

    /**
     * @brief 检查会话及用户在线状态，并返回有效会话的所属用户 ID。
     * @param sessionId 非空会话 ID。
     * @param userId 输出用户 ID；每次调用先清空，无效会话返回时保持为空。
     * @return 会话和用户均存在且用户为 ONLINE 时返回 true，否则返回 false。
     * @throws chat2Data::Chat2DataException 参数、缓存或后端故障；检查后并发退出导致归属丢失也报告异常。
     */
    bool isSessionValid(const std::string& sessionId, std::string& userId);

private:
    /**
     * @brief 退出登录前通知数据库子服务关闭该用户创建的全部连接，并清理其 Excel 副表。
     * @param userId 从待退出会话取得的用户 ID。
     * @throws chat2Data::Chat2DataException 无可用信道或通信失败时抛 DB_RPC_ERROR，清理失败时保留原错误码。
     */
    void deleteUserAllConn(const std::string& userId);

    /**
     * @brief 按用户 ID 读取旁路缓存，未命中时查 MySQL 并回填。
     * @param userId 用户 ID。
     * @return 用户信息；数据库也未找到时返回空值。
     * @throws chat2Data::Chat2DataException JSON 解析或后端操作错误。
     */
    std::optional<UserInfo> getUserById(const std::string& userId);

    /**
     * @brief 按昵称读取旁路缓存，未命中时查 MySQL 并回填。
     * @param nickname 用户昵称。
     * @return 用户信息；数据库也未找到时返回空值。
     * @throws chat2Data::Chat2DataException JSON 解析或后端操作错误。
     */
    std::optional<UserInfo> getUserByNickname(const std::string& nickname);

    /**
     * @brief 按邮箱读取旁路缓存，未命中时查 MySQL 并回填。
     * @param email 用户邮箱。
     * @return 用户信息；数据库也未找到时返回空值。
     * @throws chat2Data::Chat2DataException JSON 解析或后端操作错误。
     */
    std::optional<UserInfo> getUserByEmail(const std::string& email);

    /** @brief 从 DB 中的会话重新计算在线状态并删除用户缓存。 @param userId 用户 ID。 */
    void refreshStatus(const std::string& userId);

private:
    std::shared_ptr<SessionManager> _sessionManager;  // 构造时注入的会话管理器。
    std::shared_ptr<VerifyCodeData> _verifyCodeData;  // 构造时注入的验证码数据层，生成及验证码登录时必须提供。
    std::shared_ptr<biterpc::SvcChannels> _serviceChannels;  // 获取通知服务和数据库服务的 RPC 信道。
    std::string _dbServiceName;  // 非空时退出登录先调用数据库服务清理用户连接，空值供独立使用。
    std::string _notifyServiceName;  // 管理者配置的通知服务名称，用于选取服务发现维护的信道。
    std::shared_ptr<UserData> _userData;  // 构造时注入的用户数据访问对象。
};

}  // namespace userService
