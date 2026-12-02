#include "sessionEntity.h"

namespace chat2Data {

SessionEntity::SessionEntity() = default;

SessionEntity::SessionEntity(const std::string& sessionId, const std::string& userId)
    : _sessionId(sessionId), _userId(userId) {
}

std::uint64_t SessionEntity::getId() const noexcept {
    return _id;
}

const std::string& SessionEntity::getSessionId() const noexcept {
    return _sessionId;
}

void SessionEntity::setSessionId(const std::string& sessionId) {
    _sessionId = sessionId;
}

const std::string& SessionEntity::getUserId() const noexcept {
    return _userId;
}

void SessionEntity::setUserId(const std::string& userId) {
    _userId = userId;
}

}  // namespace chat2Data
