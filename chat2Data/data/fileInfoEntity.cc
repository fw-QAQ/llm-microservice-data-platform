#include "fileInfoEntity.h"

namespace fileService {

FileInfoEntity::FileInfoEntity() = default;

std::uint64_t FileInfoEntity::getId() const noexcept {
    return _id;
}

const std::string& FileInfoEntity::getFileId() const noexcept {
    return _fileId;
}

void FileInfoEntity::setFileId(const std::string& fileId) {
    _fileId = fileId;
}

std::uint64_t FileInfoEntity::getFileSize() const noexcept {
    return _fileSize;
}

void FileInfoEntity::setFileSize(std::uint64_t fileSize) noexcept {
    _fileSize = fileSize;
}

std::uint64_t FileInfoEntity::getUploadTime() const noexcept {
    return _uploadTime;
}

void FileInfoEntity::setUploadTime(std::uint64_t uploadTime) noexcept {
    _uploadTime = uploadTime;
}

const std::string& FileInfoEntity::getFileName() const noexcept {
    return _fileName;
}

void FileInfoEntity::setFileName(const std::string& fileName) {
    _fileName = fileName;
}

const std::string& FileInfoEntity::getFileExt() const noexcept {
    return _fileExt;
}

void FileInfoEntity::setFileExt(const std::string& fileExt) {
    _fileExt = fileExt;
}

const std::string& FileInfoEntity::getFdfsFileId() const noexcept {
    return _fdfsFileId;
}

void FileInfoEntity::setFdfsFileId(const std::string& fdfsFileId) {
    _fdfsFileId = fdfsFileId;
}

const std::string& FileInfoEntity::getUserId() const noexcept {
    return _userId;
}

void FileInfoEntity::setUserId(const std::string& userId) {
    _userId = userId;
}

const std::string& FileInfoEntity::getChatSessionId() const noexcept {
    return _chatSessionId;
}

void FileInfoEntity::setChatSessionId(const std::string& chatSessionId) {
    _chatSessionId = chatSessionId;
}

}  // namespace fileService
