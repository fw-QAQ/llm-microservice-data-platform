#include "chatSessionEntity.h"

namespace aiService {

ChatSessionEntity::ChatSessionEntity() = default;

std::uint64_t ChatSessionEntity::getId() const {
    return _id;
}

const std::string& ChatSessionEntity::getChatSessionId() const {
    return _chatSessionId;
}

void ChatSessionEntity::setChatSessionId(const std::string& value) {
    _chatSessionId = value;
}

const std::string& ChatSessionEntity::getUserId() const {
    return _userId;
}

void ChatSessionEntity::setUserId(const std::string& value) {
    _userId = value;
}

std::string ChatSessionEntity::getTitle() const {
    return _title.null() ? std::string() : *_title;
}

void ChatSessionEntity::setTitle(const std::string& value) {
    if (value.empty()) {
        _title.reset();
    } else {
        _title = value;
    }
}

std::int64_t ChatSessionEntity::getCreatedAt() const {
    return _createdAt;
}

void ChatSessionEntity::setCreatedAt(std::int64_t value) {
    _createdAt = value;
}

std::int64_t ChatSessionEntity::getUpdatedAt() const {
    return _updatedAt;
}

void ChatSessionEntity::setUpdatedAt(std::int64_t value) {
    _updatedAt = value;
}

std::int32_t ChatSessionEntity::getMessageCount() const {
    return _messageCount;
}

void ChatSessionEntity::setMessageCount(std::int32_t value) {
    _messageCount = value;
}

const std::string& ChatSessionEntity::getModel() const {
    return _model;
}

void ChatSessionEntity::setModel(const std::string& value) {
    _model = value;
}

std::string ChatSessionEntity::getFileId() const {
    return _fileId.null() ? std::string() : *_fileId;
}

void ChatSessionEntity::setFileId(const std::string& value) {
    if (value.empty()) {
        _fileId.reset();
    } else {
        _fileId = value;
    }
}

std::uint64_t ChatSessionEntity::getBindingOrder() const {
    return _bindingOrder;
}

void ChatSessionEntity::setBindingOrder(std::uint64_t value) {
    _bindingOrder = value;
}

const std::string& ChatSessionEntity::getSessionType() const {
    return _sessionType;
}

void ChatSessionEntity::setSessionType(const std::string& value) {
    _sessionType = value;
}

std::string ChatSessionEntity::getDbConnectionInfo() const {
    return _dbConnectionInfo.null() ? std::string() : *_dbConnectionInfo;
}

void ChatSessionEntity::setDbConnectionInfo(const std::string& value) {
    if (value.empty()) {
        _dbConnectionInfo.reset();
    } else {
        _dbConnectionInfo = value;
    }
}

}  // namespace aiService
