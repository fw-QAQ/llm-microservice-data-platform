#include <chrono>
#include <thread>
#include <utility>

#include <bite_scaffold/log.h>

#include "errorHandler.h"
#include "sessionData.h"
#include "sessionManager.h"
#include "userData.h"
#include "utils.h"

namespace userService {

SessionManager::SessionManager(std::shared_ptr<SessionData> sessionData, std::shared_ptr<UserData> userData)
    : _sessionData(std::move(sessionData)),
      _userData(std::move(userData)) {
    if (!_sessionData || !_userData) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }
}

std::string SessionManager::createSession(const std::string& userId) {
    // 同一管理器内串行执行会话读写；锁不提供跨进程的数据库与缓存事务保证。
    std::lock_guard<std::mutex> lock(_mutex);
    //1.生成新的会话ID并绑定用户
    SessionInfo sessionInfo;
    sessionInfo._sessionId = chat2Data::Utils::uuid();
    sessionInfo._userId = userId;
    //2.保存会话信息到数据库
    // 新 UUID 会话按设计没有旧缓存需要删除，正常返回即表示 DB 提交成功。
    _sessionData->saveSession(sessionInfo);
    return sessionInfo._sessionId;
}

bool SessionManager::isSessionValid(const std::string& sessionId) {
    std::lock_guard<std::mutex> lock(_mutex);
    //1.获取会话信息
    const auto session = findSession(sessionId);
    if (!session) {
        // 查询成功但没有记录属于无效会话；后端异常由数据层抛出，不会走到这个分支。
        return false;
    }
    //2.缓存中获取用户信息
    auto user = _userData->getUserByIdFromCache(session->_userId);
    if (!user) {
        //3.从数据库中获取用户信息，并添加到缓存
        user = _userData->getUserById(session->_userId);
        if (user) {
            _userData->updateUserCache(*user);
        }
    }
    //4.检测用户是否处于在线状态
    // 会话存在但用户已缺失或离线时同样无效；不根据会话存在与否擅自重算用户状态。
    return user && user->_status == UserStatus::ONLINE;
}

bool SessionManager::deleteSession(const std::string& sessionId) {
    constexpr int CACHE_DELETE_DELAY_MILLISECONDS = 500;
    std::lock_guard<std::mutex> lock(_mutex);

    //1.先删除会话缓存；失败时直接抛出异常，此时数据库尚未修改
    _sessionData->deleteSessionFromCache(sessionId);

    //2.删除数据库中的会话信息，正常返回表示事务已提交
    const bool deleted = _sessionData->deleteSession(sessionId);

    //3.休眠 500 毫秒，等待其他实例在删除期间发起的旧数据回填；保持本实例的互斥锁直到流程结束
    std::this_thread::sleep_for(std::chrono::milliseconds(CACHE_DELETE_DELAY_MILLISECONDS));

    //4.再次删除缓存，清理其他实例可能回填的旧会话；数据库记录已不存在时也执行此步骤
    try {
        _sessionData->deleteSessionFromCache(sessionId);
    } catch (const chat2Data::Chat2DataException&) {
        ERR("会话已从数据库删除，但延迟删除缓存失败: sessionId={}", sessionId);
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_INVALIDATION_ERROR);
    }
    INF("{}", "登录会话删除完成");
    return deleted;
}

std::string SessionManager::getUserId(const std::string& sessionId) {
    std::lock_guard<std::mutex> lock(_mutex);
    //1.获取会话信息并检测是否存在
    // 这里只解析所属用户，离线用户退出时仍需要定位和清理自己的旧会话。
    const auto session = findSession(sessionId);
    if (!session) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_SESSION_INVALID);
    }
    //2.返回会话所属的用户ID
    return session->_userId;
}

std::optional<SessionInfo> SessionManager::findSession(const std::string& sessionId) {
    //1.从缓存读取，命中时直接返回
    auto sessionInfo = _sessionData->getSessionByIdFromCache(sessionId);
    if (sessionInfo) {
        return sessionInfo;
    }

    //2.未命中时查询数据库，未找到是正常查询结果
    sessionInfo = _sessionData->getSessionById(sessionId);
    if (!sessionInfo) {
        WRN("未找到会话: sessionId={}", sessionId);
        return std::nullopt;
    }

    //3.回填会话缓存；调用方持有互斥锁，防止与本管理器的退出操作交错
    _sessionData->updateSessionCache(*sessionInfo);
    return sessionInfo;
}

}  // namespace userService
