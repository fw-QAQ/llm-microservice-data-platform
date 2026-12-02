#include "userEntity.h"

namespace chat2Data {

UserEntity::UserEntity() = default;

UserEntity::UserEntity(const std::string& userId, const std::string& nickname,
                       const std::string& email, const std::string& encryptedPassword)
    : _userId(userId), _nickname(nickname), _email(email), _password(encryptedPassword) {
}

std::uint64_t UserEntity::getId() const noexcept {
    return _id;
}

const std::string& UserEntity::getUserId() const noexcept {
    return _userId;
}

void UserEntity::setUserId(const std::string& userId) {
    _userId = userId;
}

const std::string& UserEntity::getNickname() const noexcept {
    return _nickname;
}

void UserEntity::setNickname(const std::string& nickname) {
    _nickname = nickname;
}

const std::string& UserEntity::getEmail() const noexcept {
    return _email;
}

void UserEntity::setEmail(const std::string& email) {
    _email = email;
}

const std::string& UserEntity::getPassword() const noexcept {
    return _password;
}

void UserEntity::setPassword(const std::string& encryptedPassword) {
    _password = encryptedPassword;
}

UserStatus UserEntity::getStatus() const noexcept {
    return _status;
}

void UserEntity::setStatus(UserStatus status) noexcept {
    _status = status;
}

}  // namespace chat2Data
