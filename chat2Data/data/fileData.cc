#include <iterator>
#include <unordered_map>
#include <utility>

#include <bite_scaffold/json_util.h>
#include <bite_scaffold/log.h>
#include <mysql/mysqld_error.h>
#include <odb/database.hxx>
#include <odb/mysql/exceptions.hxx>
#include <odb/transaction.hxx>
#include <sw/redis++/queued_redis.h>

#include "chatSessionEntity-odb.hxx"
#include "errorHandler.h"
#include "fileData.h"
#include "fileInfoEntity-odb.hxx"

namespace fileService {

FileData::FileData(std::shared_ptr<odb::database> database, std::shared_ptr<sw::redis::Redis> redis)
    : _database(std::move(database)), _redis(std::move(redis)) {
    if (!_database || !_redis) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
}

void FileData::saveFileInfo(const FileInfo& fileInfo) {
    try {
        //1.开启事务并按业务文件 ID 查询，更新不改变自增主键
        odb::transaction trans(_database->begin());
        auto existingFile = _database->query_one<FileInfoEntity>(
            (odb::query<FileInfoEntity>::fileId == fileInfo._fileId) + " FOR UPDATE");

        //2.存在则更新，不存在则插入；原归属不能被旧请求覆盖
        if (existingFile) {
            if (existingFile->getUserId() != fileInfo._userId) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_ACCESS_DENIED);
            }
            existingFile->setFileName(fileInfo._fileName);
            existingFile->setFileSize(static_cast<std::uint64_t>(fileInfo._fileSize));
            existingFile->setUploadTime(static_cast<std::uint64_t>(fileInfo._uploadTime));
            existingFile->setFileExt(fileInfo._fileExt);
            existingFile->setFdfsFileId(fileInfo._fdfsFileId);
            existingFile->setUserId(fileInfo._userId);
            existingFile->setChatSessionId(fileInfo._chatSessionId);
            _database->update(*existingFile);
        } else {
            FileInfoEntity file;
            file.setFileId(fileInfo._fileId);
            file.setFileName(fileInfo._fileName);
            file.setFileSize(static_cast<std::uint64_t>(fileInfo._fileSize));
            file.setUploadTime(static_cast<std::uint64_t>(fileInfo._uploadTime));
            file.setFileExt(fileInfo._fileExt);
            file.setFdfsFileId(fileInfo._fdfsFileId);
            file.setUserId(fileInfo._userId);
            file.setChatSessionId(fileInfo._chatSessionId);
            _database->persist(file);
        }

        //3.提交成功后记录日志，缓存由业务层失效
        trans.commit();
        INF("文件信息保存完成: fileId={}, action={}", fileInfo._fileId, existingFile ? "update" : "insert");
    } catch (const odb::mysql::database_exception& error) {
        ERR("保存文件信息失败: fileId={}, reason={}", fileInfo._fileId, error.what());
        if (error.error() == ER_DUP_ENTRY) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_DUPLICATE_DATA);
        }
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_MYSQL_ERROR);
    } catch (const odb::exception& error) {
        ERR("保存文件信息失败: fileId={}, reason={}", fileInfo._fileId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_MYSQL_ERROR);
    }
}

std::optional<FileInfo> FileData::getFileInfoById(const std::string& fileId) {
    try {
        //1.开启事务，按文件 ID 查询并提交
        odb::transaction trans(_database->begin());
        const auto file = _database->query_one<FileInfoEntity>(odb::query<FileInfoEntity>::fileId == fileId);
        trans.commit();

        //2.正常未找到返回空值，后端故障由异常单独报告
        if (!file) {
            return std::nullopt;
        }
        FileInfo fileInfo;
        fileInfo._fileId = (*file).getFileId();
        fileInfo._fileName = (*file).getFileName();
        fileInfo._fileSize = static_cast<std::int64_t>((*file).getFileSize());
        fileInfo._uploadTime = static_cast<std::int64_t>((*file).getUploadTime());
        fileInfo._fileExt = (*file).getFileExt();
        fileInfo._fdfsFileId = (*file).getFdfsFileId();
        fileInfo._userId = (*file).getUserId();
        fileInfo._chatSessionId = (*file).getChatSessionId();
        return fileInfo;
    } catch (const odb::exception& error) {
        ERR("查询文件失败: fileId={}, reason={}", fileId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_MYSQL_ERROR);
    }
}

std::vector<FileInfo> FileData::getFileListByUserId(const std::string& userId) {
    try {
        //1.在事务中直接按用户查询，不建立用户文件列表缓存
        odb::transaction trans(_database->begin());
        auto files = _database->query<FileInfoEntity>(
            (odb::query<FileInfoEntity>::userId == userId) + " ORDER BY uploadTime DESC, id DESC");

        //2.ODB 结果迭代需要有效事务，读取完整列表后再提交
        std::vector<FileInfo> fileList;
        for (const auto& file : files) {
            FileInfo fileInfo;
            fileInfo._fileId = file.getFileId();
            fileInfo._fileName = file.getFileName();
            fileInfo._fileSize = static_cast<std::int64_t>(file.getFileSize());
            fileInfo._uploadTime = static_cast<std::int64_t>(file.getUploadTime());
            fileInfo._fileExt = file.getFileExt();
            fileInfo._fdfsFileId = file.getFdfsFileId();
            fileInfo._userId = file.getUserId();
            fileInfo._chatSessionId = file.getChatSessionId();
            fileList.push_back(std::move(fileInfo));
        }
        trans.commit();
        return fileList;
    } catch (const odb::exception& error) {
        ERR("查询用户文件列表失败: userId={}, reason={}", userId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_MYSQL_ERROR);
    }
}

bool FileData::updateFastDfsFileId(const std::string& fileId, const std::string& fdfsFileId) {
    try {
        //1.开启事务
        odb::transaction trans(_database->begin());

        //2.查询文件信息，已有上传内容时不能再次填写新的存储 ID
        auto file = _database->query_one<FileInfoEntity>(
            (odb::query<FileInfoEntity>::fileId == fileId) + " FOR UPDATE");
        if (!file || (!fdfsFileId.empty() && !file->getFdfsFileId().empty())) {
            trans.commit();
            return false;
        }

        //3.更新 FastDFS 文件 ID
        file->setFdfsFileId(fdfsFileId);
        _database->update(*file);

        //4.提交事务
        trans.commit();
        INF("文件存储标识更新完成: fileId={}", fileId);
        return true;
    } catch (const odb::exception& error) {
        ERR("更新文件存储标识失败: fileId={}, reason={}", fileId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_MYSQL_ERROR);
    }
}

bool FileData::updateChatSessionId(const std::string& fileId, const std::string& chatSessionId,
                                   const std::string& userId) {
    try {
        //1.与 AI 服务按相同顺序先锁文件，避免检查关联期间文件被删除或另一个会话完成绑定。
        odb::transaction trans(_database->begin());
        std::shared_ptr<FileInfoEntity> file = _database->query_one<FileInfoEntity>(
            (odb::query<FileInfoEntity>::fileId == fileId) + " FOR UPDATE");
        if (!file || file->getFileId() != fileId) {
            trans.commit();
            return false;
        }
        if (file->getUserId() != userId) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_ACCESS_DENIED);
        }
        if (file->getFileExt() != ".xlsx") {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
        }
        if (file->getFdfsFileId().empty()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_CONTENT_NOT_UPLOADED);
        }

        //2.文件表只展示最近绑定的 Excel 会话。正常请求只查最新一行，重试旧请求时再核对原关联。
        using Session = aiService::ChatSessionEntity;
        using SessionQuery = odb::query<Session>;
        const std::shared_ptr<Session> latest = _database->query_one<Session>(
            (SessionQuery::fileId == fileId) + " ORDER BY bindingOrder DESC LIMIT 1");
        if (!latest) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
        }
        const bool isLatest = latest->getChatSessionId() == chatSessionId;  // 只有最新绑定可以更新入口。
        std::shared_ptr<Session> target = latest;
        if (!isLatest) {
            target = _database->query_one<Session>(SessionQuery::chatSessionId == chatSessionId);
        }
        if (!target || target->getChatSessionId() != chatSessionId || target->getFileId() != fileId ||
            target->getUserId() != userId || target->getSessionType() != "excel") {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
        }

        //3.旧请求迟到时保留新入口。即使本次没有写入，也让业务层重新清理可能过期的缓存。
        if (isLatest && latest->getBindingOrder() > 0 && file->getChatSessionId() != chatSessionId) {
            file->setChatSessionId(chatSessionId);
            _database->update(*file);
        }
        trans.commit();
        return true;
    } catch (const odb::exception& error) {
        ERR("更新文件聊天关联失败: fileId={}, reason={}", fileId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_MYSQL_ERROR);
    }
}

std::vector<std::string> FileData::getChatSessionIdsByFileId(const std::string& fileId) {
    try {
        //1.文件表只记录最近的 Excel 会话。按外键查找才能覆盖历史会话及 SQLite 会话。
        odb::transaction trans(_database->begin());
        odb::result<aiService::ChatSessionEntity> sessions = _database->query<aiService::ChatSessionEntity>(
            odb::query<aiService::ChatSessionEntity>::fileId == fileId);

        //2.只返回清理所需的 ID，事务结束后再发起 RPC，避免跨进程等待数据库锁。
        std::vector<std::string> ids;
        for (const aiService::ChatSessionEntity& session : sessions) {
            ids.push_back(session.getChatSessionId());
        }
        trans.commit();
        return ids;
    } catch (const odb::exception&) {
        ERR("查询待清理的聊天会话失败: fileId={}", fileId);
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_MYSQL_ERROR);
    }
}

bool FileData::deleteFileInfoById(const std::string& fileId, const std::string& expectedFdfsFileId) {
    try {
        //1.开启事务，查询文件当前的信息
        odb::transaction trans(_database->begin());
        auto file = _database->query_one<FileInfoEntity>(
            (odb::query<FileInfoEntity>::fileId == fileId) + " FOR UPDATE");
        // 文件已删除或存储 ID 已改变时停止删除，保留其他请求刚上传的内容。
        if (!file || file->getFdfsFileId() != expectedFdfsFileId) {
            trans.commit();
            return false;
        }

        //2.清理期间可能新建会话。持有文件行锁时复查，避免级联删除后丢失还需要通知 SDK 的 ID。
        if (!_database->query<aiService::ChatSessionEntity>(
                odb::query<aiService::ChatSessionEntity>::fileId == fileId).empty()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_CONCURRENT_MODIFICATION);
        }

        //3.由数据库外键级联删除 worksheet，FastDFS 和 Redis 由业务层处理
        _database->erase(*file);
        trans.commit();
        INF("文件及映射删除完成: fileId={}", fileId);
        return true;
    } catch (const odb::exception& error) {
        ERR("删除文件信息失败: fileId={}, reason={}", fileId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_MYSQL_ERROR);
    }
}

void FileData::updateFileCache(const FileInfo& fileInfo) {
    try {
        //1.生成键并组织完整记录，不包含已取消的状态和本地存储路径
        const std::string key = "file:" + fileInfo._fileId;
        Json::Value fileJson(Json::objectValue);
        fileJson["fileId"] = fileInfo._fileId;
        fileJson["fileName"] = fileInfo._fileName;
        fileJson["fileSize"] = static_cast<Json::Int64>(fileInfo._fileSize);
        fileJson["uploadTime"] = static_cast<Json::Int64>(fileInfo._uploadTime);
        fileJson["fileExt"] = fileInfo._fileExt;
        fileJson["fdfsFileId"] = fileInfo._fdfsFileId;
        fileJson["userId"] = fileInfo._userId;
        fileJson["chatSessionId"] = fileInfo._chatSessionId;

        //2.Hash 每个字段独立 JSON 编码，保持与已有用户和会话缓存一致
        std::unordered_map<std::string, std::string> fields;
        for (const auto& name : fileJson.getMemberNames()) {
            std::string encoded;
            if (!bitejson::serialize(fileJson[name], &encoded)) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_JSON_ERROR);
            }
            fields.emplace(name, encoded);
        }

        //3.MULTI/EXEC 替换 Hash 并设置固定三天 TTL，检查每条回复以传播命令错误
        auto transaction = _redis->transaction(true);
        transaction.del(key);
        transaction.hset(key, fields.begin(), fields.end());
        transaction.expire(key, CACHE_TTL_SECONDS);
        auto replies = transaction.exec();
        for (std::size_t index = 0; index < replies.size(); ++index) {
            static_cast<void>(replies.get<long long>(index));
        }
    } catch (const sw::redis::Error& error) {
        ERR("写入文件缓存失败: fileId={}, reason={}", fileInfo._fileId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_REDIS_ERROR);
    }
}

std::optional<FileInfo> FileData::getFileInfoFromCache(const std::string& fileId) {
    try {
        //1.生成键并读取完整 Hash，未命中不回源
        const std::string key = "file:" + fileId;
        std::unordered_map<std::string, std::string> fields;
        _redis->hgetall(key, std::inserter(fields, fields.end()));
        if (fields.empty()) {
            return std::nullopt;
        }

        //2.按统一写入格式解码，不重复检查字段类型、数量和归属
        Json::Value fileJson(Json::objectValue);
        for (const auto& field : fields) {
            std::string error;
            if (!bitejson::unserialize(field.second, &fileJson[field.first], &error)) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_CACHE_FORMAT_ERROR);
            }
        }
        FileInfo fileInfo;
        fileInfo._fileId = fileJson["fileId"].asString();
        fileInfo._fileName = fileJson["fileName"].asString();
        fileInfo._fileSize = fileJson["fileSize"].asInt64();
        fileInfo._uploadTime = fileJson["uploadTime"].asInt64();
        fileInfo._fileExt = fileJson["fileExt"].asString();
        fileInfo._fdfsFileId = fileJson["fdfsFileId"].asString();
        fileInfo._userId = fileJson["userId"].asString();
        fileInfo._chatSessionId = fileJson["chatSessionId"].asString();
        return fileInfo;
    } catch (const sw::redis::Error& error) {
        ERR("读取文件缓存失败: fileId={}, reason={}", fileId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_REDIS_ERROR);
    }
}

void FileData::deleteFileCache(const std::string& fileId) {
    try {
        //1.直接使用专用删除接口，键不存在不是后端故障
        _redis->del("file:" + fileId);
    } catch (const sw::redis::Error& error) {
        ERR("删除文件缓存失败: fileId={}, reason={}", fileId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_REDIS_ERROR);
    }
}

}  // namespace fileService
