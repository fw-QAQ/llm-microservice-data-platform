#include "worksheetEntity.h"

namespace fileService {

WorksheetEntity::WorksheetEntity() = default;

std::uint64_t WorksheetEntity::getId() const noexcept {
    return _id;
}

const std::string& WorksheetEntity::getFileId() const noexcept {
    return _fileId;
}

void WorksheetEntity::setFileId(const std::string& fileId) {
    _fileId = fileId;
}

const std::string& WorksheetEntity::getWorksheetName() const noexcept {
    return _worksheetName;
}

void WorksheetEntity::setWorksheetName(const std::string& worksheetName) {
    _worksheetName = worksheetName;
}

const std::string& WorksheetEntity::getDbTableName() const noexcept {
    return _dbTableName;
}

void WorksheetEntity::setDbTableName(const std::string& dbTableName) {
    _dbTableName = dbTableName;
}

}  // namespace fileService
