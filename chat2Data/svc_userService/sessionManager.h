#pragma once

#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace userService {

class SessionData;
class UserData;
struct SessionInfo;

// 会话业务参数由 UserBusiness 入口校验，本类负责会话持久化与缓存编排。
class SessionManager {
public:
    /**
     * @brief 注入会话与用户数据层。
     * @param sessionData 非空的会话数据访问对象。
     * @param userData 非空的用户数据访问对象，用于检测会话所属用户的在线状态。
     */
    SessionManager(std::shared_ptr<SessionData> sessionData, std::shared_ptr<UserData> userData);

    /** @brief 使用新 UUID 创建会话，仅保存 DB，首次读取时再回填缓存。 @param userId 用户 ID。 @return 新会话 ID。 */
    std::string createSession(const std::string& userId);

    /**
     * @brief 按旁路缓存策略获取会话及用户信息，检测用户是否处于在线状态。
     * @param sessionId 会话 ID。
     * @return 会话和用户均存在且用户为 ONLINE 时返回 true，其余正常查询结果返回 false。
     * @throws chat2Data::Chat2DataException JSON 解析失败或后端操作失败。
     */
    bool isSessionValid(const std::string& sessionId);

    /**
     * @brief 删除指定会话，依次删缓存、删 DB、休眠 500 毫秒、再次删缓存，允许重复退出。
     * @param sessionId 会话 ID。
     * @return DB 是否删除了记录。
     * @throws chat2Data::Chat2DataException 后端操作失败；DB 提交后再次删缓存失败报告缓存失效异常。
     * @note 休眠期间继续持有本管理器的互斥锁，同实例的其他会话操作需等待本流程结束。
     */
    bool deleteSession(const std::string& sessionId);

    /**
     * @brief 获取会话所属用户 ID，仅解析归属关系，不检测用户是否在线。
     * @param sessionId 会话 ID。
     * @return 会话所属用户 ID；会话不存在时抛出 USER_SESSION_INVALID。
     * @note 允许退出流程在用户已离线时定位旧会话；有效性检测应调用 isSessionValid。
     */
    std::string getUserId(const std::string& sessionId);

private:
    /**
     * @brief 按旁路缓存策略读取会话，未命中时查 MySQL 并回填。
     * @param sessionId 会话 ID，调用方须已持有 _mutex。
     * @return 会话信息；数据库也未找到时返回空值。
     * @throws chat2Data::Chat2DataException JSON 解析或后端操作错误。
     */
    std::optional<SessionInfo> findSession(const std::string& sessionId);

    std::shared_ptr<SessionData> _sessionData;  // 由调用方创建的会话数据访问对象。
    std::shared_ptr<UserData> _userData;  // 由调用方创建的用户数据层，用于查询会话所属用户及在线状态。
    std::mutex _mutex;  // 串行化本管理器的读取回填和删除，防止本实例退出后又回填旧会话。
};

}  // namespace userService
