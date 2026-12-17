#include <codecvt>
#include <functional>
#include <locale>
#include <stdexcept>
#include <utility>

#include "chatSessionData.h"
#include "chatSessionMgr.h"
#include "errorHandler.h"
#include "fileData.h"

namespace aiService {

ChatSessionMgr::ChatSessionMgr(std::shared_ptr<ChatSessionData> data, std::shared_ptr<fileService::FileData> files)
    : _data(std::move(data)), _files(std::move(files)) {
    if (!_data || !_files) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::AI_INVALID_ARGUMENT);
    }
}

bool ChatSessionMgr::isSessionOwner(const ChatSessionInfo& info, const std::string& userId) const {
    return info._userId == userId;
}

void ChatSessionMgr::saveChatSession(const ChatSessionInfo& info) {
    //1.标题取首条消息的前 20 个字符。按字节截断会把中文或表情切成不完整的 UTF-8。
    constexpr std::size_t MAX_TITLE_LENGTH = 20;
    ChatSessionInfo sessionInfo = info;
    if (!info._title.empty()) {
        try {
            std::wstring_convert<std::codecvt_utf8<char32_t>, char32_t> converter;
            const std::u32string characters = converter.from_bytes(info._title);
            // 输入末尾缺少字节时，转换器可能只返回已读部分而不抛异常。
            if (converter.converted() != info._title.size()) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::AI_INVALID_ARGUMENT);
            }
            if (characters.size() > MAX_TITLE_LENGTH) {
                sessionInfo._title = converter.to_bytes(characters.substr(0, MAX_TITLE_LENGTH));
            }
        } catch (const std::range_error&) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::AI_INVALID_ARGUMENT);
        }
    }

    //2.持锁覆盖写入和缓存失效，防止旧值在提交后又被同一实例回填。
    // 根据会话 ID 选择互斥锁，保证同一会话的数据库和缓存操作串行执行。
    std::size_t index = std::hash<std::string>()(info._chatSessionId) % LOCK_COUNT;
    std::lock_guard<std::mutex> lock(_locks[index]);
    _data->saveChatSession(sessionInfo);

    //3.数据库写入完成才删除缓存，下一次查询会加载最新记录。
    _data->deleteChatSessionCache(info._chatSessionId);
}

std::vector<ChatSessionInfo> ChatSessionMgr::getChatSessionsByUserId(const std::string& userId) {
    return _data->getChatSessionsByUserId(userId);
}

std::optional<ChatSessionInfo> ChatSessionMgr::getChatSessionById(const std::string& id) {
    //1.缓存命中不刷新有效期，Redis 故障由数据层抛出。
    std::lock_guard<std::mutex> lock(_locks[std::hash<std::string>()(id) % LOCK_COUNT]);
    std::optional<ChatSessionInfo> info = _data->getChatSessionFromCache(id);
    if (info) {
        return info;
    }

    //2.只回填已存在的记录，未找到保留空值。
    info = _data->getChatSessionById(id);
    if (info) {
        _data->updateChatSessionCache(*info);
    }
    return info;
}

void ChatSessionMgr::invalidateCaches(const ChatSessionInfo& info) {
    //1.先清理会话，即使失败也要继续尝试清理 Excel 的反向关联。
    bool failed = false;  // 任意删除失败时置为 true。
    try {
        _data->deleteChatSessionCache(info._chatSessionId);
    } catch (const chat2Data::Chat2DataException&) {
        failed = true;
    }

    //2.SQLite 没有反向关联，文件内容不变。
    if (info._sessionType == "excel" && !info._fileId.empty()) {
        try {
            _files->deleteFileCache(info._fileId);
        } catch (const chat2Data::Chat2DataException&) {
            failed = true;
        }
    }
    if (failed) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::AI_REDIS_ERROR);
    }
}

void ChatSessionMgr::deleteChatSession(const ChatSessionInfo& info) {
    //1.先提交会话删除和反向关联清理，再处理两个缓存。
    std::lock_guard<std::mutex> lock(_locks[std::hash<std::string>()(info._chatSessionId) % LOCK_COUNT]);
    if (!_data->deleteChatSessionById(info)) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::AI_SESSION_NOT_FOUND);
    }
    //2.缓存失效失败也不能回滚已经提交的删除。
    invalidateCaches(info);
}

void ChatSessionMgr::updateSessionFile(const ChatSessionInfo& info, const std::string& fileId) {
    //1.只更新关联字段，避免用早先读取的标题、消息数覆盖新值。
    std::lock_guard<std::mutex> lock(_locks[std::hash<std::string>()(info._chatSessionId) % LOCK_COUNT]);
    _data->updateSessionFile(info, fileId);

    //2.重复提交也要重试上次可能失败的缓存删除。文件缓存由写入快捷入口的文件服务清理。
    _data->deleteChatSessionCache(info._chatSessionId);
}

}  // namespace aiService
