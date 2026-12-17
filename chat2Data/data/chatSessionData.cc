#include <iterator>
#include <unordered_map>
#include <utility>

#include <bite_scaffold/json_util.h>
#include <bite_scaffold/log.h>
#include <odb/database.hxx>
#include <odb/transaction.hxx>
#include <sw/redis++/queued_redis.h>

#include "chatSessionData.h"
#include "chatSessionEntity-odb.hxx"
#include "errorHandler.h"
#include "fileInfoEntity-odb.hxx"

namespace aiService {
namespace {

using chat2Data::Chat2DataException;
using chat2Data::ErrorCode;
using fileService::FileInfoEntity;
using SessionQuery = odb::query<ChatSessionEntity>;

/** @brief 把已加载的行转换成业务对象，隐藏 MySQL 主键和可空字段的存储形式。 */
ChatSessionInfo readSession(const ChatSessionEntity& row) {
    ChatSessionInfo info;
    info._chatSessionId = row.getChatSessionId();
    info._userId = row.getUserId();
    info._title = row.getTitle();
    info._createdAt = row.getCreatedAt();
    info._updatedAt = row.getUpdatedAt();
    info._messageCount = row.getMessageCount();
    info._model = row.getModel();
    info._fileId = row.getFileId();
    info._sessionType = row.getSessionType();
    info._dbConnectionInfo = row.getDbConnectionInfo();
    return info;
}

/**
 * @brief 在调用方事务内锁定文件，供新建 SQLite 会话、关联及删除使用。
 * @return 文件行。文件已删、未上传、归属或类型不符时抛异常，锁在事务结束时释放。
 */
std::shared_ptr<FileInfoEntity> lockFile(odb::database& database, const ChatSessionInfo& info,
                                         const std::string& fileId) {
    //1.总是先锁文件，再锁聊天会话，避免两个请求按相反顺序等待彼此。
    std::shared_ptr<FileInfoEntity> file = database.query_one<FileInfoEntity>(
        (odb::query<FileInfoEntity>::fileId == fileId) + " FOR UPDATE");
    if (!file || file->getFileId() != fileId || file->getUserId() != info._userId) {
        throw Chat2DataException(ErrorCode::AI_ACCESS_DENIED);
    }

    //2.文件上传完成后才能绑定。SQLite 文件不使用文件表里的 Excel 会话字段。
    const std::string extension = info._sessionType == "excel" ? ".xlsx" : ".db";
    if (file->getFileExt() != extension || file->getFdfsFileId().empty()) {
        throw Chat2DataException(ErrorCode::AI_FILE_MISMATCH);
    }
    return file;
}

}  // namespace

ChatSessionData::ChatSessionData(std::shared_ptr<odb::database> database, std::shared_ptr<sw::redis::Redis> redis)
    : _database(std::move(database)), _redis(std::move(redis)) {
    if (!_database || !_redis) {
        throw Chat2DataException(ErrorCode::AI_INVALID_ARGUMENT);
    }
}

void ChatSessionData::saveChatSession(const ChatSessionInfo& info) {
    try {
        //1.SQLite 会话创建时就有文件 ID，锁住文件后校验归属，防止引用其他用户的文件。
        odb::transaction trans(_database->begin());
        if (!info._fileId.empty()) {
            lockFile(*_database, info, info._fileId);
        }
        std::shared_ptr<ChatSessionEntity>result = _database->query_one<ChatSessionEntity>(
            (SessionQuery::chatSessionId == info._chatSessionId) + " FOR UPDATE");

        //2.已有记录只更新可变元数据，文件绑定由专用方法维护，防止旧消息覆盖新的绑定。
        if (result) {
            if (result->getUserId() != info._userId || result->getChatSessionId() != info._chatSessionId) {
                throw Chat2DataException(ErrorCode::AI_ACCESS_DENIED);
            }
            if (result->getFileId() != info._fileId || result->getSessionType() != info._sessionType) {
                throw Chat2DataException(ErrorCode::AI_FILE_MISMATCH);
            }
            result->setTitle(info._title);
            result->setUpdatedAt(info._updatedAt);
            result->setMessageCount(info._messageCount);
            result->setModel(info._model);
            result->setDbConnectionInfo(info._dbConnectionInfo);
            _database->update(*result);
        } else {
            ChatSessionEntity row;
            row.setChatSessionId(info._chatSessionId);
            row.setUserId(info._userId);
            row.setTitle(info._title);
            row.setCreatedAt(info._createdAt);
            row.setUpdatedAt(info._updatedAt);
            row.setMessageCount(info._messageCount);
            row.setModel(info._model);
            row.setFileId(info._fileId);
            row.setSessionType(info._sessionType);
            row.setDbConnectionInfo(info._dbConnectionInfo);
            _database->persist(row);
        }
        trans.commit();
        INF("保存聊天会话完成: chatSessionId={}", info._chatSessionId);
    } catch (const odb::exception&) {
        // 数据库异常可能包含连接信息字段值，日志仅记录操作和业务 ID。
        ERR("会话写入或提交失败: chatSessionId={}", info._chatSessionId);
        throw Chat2DataException(ErrorCode::AI_MYSQL_ERROR);
    }
}

std::optional<ChatSessionInfo> ChatSessionData::getChatSessionById(const std::string& id) {
    try {
        //1.读取完整实体，在提交后仍由智能指针持有。
        odb::transaction trans(_database->begin());
        std::shared_ptr<ChatSessionEntity> row = _database->query_one<ChatSessionEntity>(
            SessionQuery::chatSessionId == id);
        trans.commit();

        //2.MySQL 默认排序规则可能忽略大小写，缓存和 SDK 必须使用同一个精确 ID。
        if (!row || row->getChatSessionId() != id) {
            return std::nullopt;
        }
        return readSession(*row);
    } catch (const odb::exception&) {
        ERR("查询聊天会话失败: chatSessionId={}", id);
        throw Chat2DataException(ErrorCode::AI_MYSQL_ERROR);
    }
}

std::vector<ChatSessionInfo> ChatSessionData::getChatSessionsByUserId(const std::string& userId) {
    try {
        //1.相同秒数内新建的会话用自增主键确定先后顺序。
        odb::transaction trans(_database->begin());
        odb::result<ChatSessionEntity> rows = _database->query<ChatSessionEntity>(
            (SessionQuery::userId == userId) + " ORDER BY updatedAt DESC, id DESC");

        //2.结果迭代器依赖当前事务，提交前将每条匹配的记录复制到列表。
        std::vector<ChatSessionInfo> sessions;
        for (const ChatSessionEntity& row : rows) {
            if (row.getUserId() == userId) {
                sessions.push_back(readSession(row));
            }
        }
        trans.commit();
        return sessions;
    } catch (const odb::exception&) {
        ERR("查询聊天列表失败: userId={}", userId);
        throw Chat2DataException(ErrorCode::AI_MYSQL_ERROR);
    }
}

void ChatSessionData::updateSessionFile(const ChatSessionInfo& info, const std::string& fileId) {
    try {
        //1.在锁内检查最新记录，禁止给已删除的会话重新插入数据。
        odb::transaction trans(_database->begin());
        lockFile(*_database, info, fileId);
        std::shared_ptr<ChatSessionEntity> row = _database->query_one<ChatSessionEntity>(
            (SessionQuery::chatSessionId == info._chatSessionId) + " FOR UPDATE");
        if (!row || row->getChatSessionId() != info._chatSessionId || row->getUserId() != info._userId) {
            throw Chat2DataException(ErrorCode::AI_SESSION_NOT_FOUND);
        }
        if (row->getSessionType() != info._sessionType ||
            (!row->getFileId().empty() && row->getFileId() != fileId)) {
            throw Chat2DataException(ErrorCode::AI_FILE_MISMATCH);
        }

        //2.只在首次关联时分配序号。同一文件的绑定都先取得文件行锁，先提交的会话排在前面。
        // 创建得早的会话也可能最后绑定，重试旧会话时不能把它重新排到最后。
        if (row->getFileId().empty()) {
            if (row->getSessionType() == "excel") {
                const std::shared_ptr<ChatSessionEntity> latest = _database->query_one<ChatSessionEntity>(
                    (SessionQuery::fileId == fileId) + " ORDER BY bindingOrder DESC LIMIT 1");
                row->setBindingOrder(latest ? latest->getBindingOrder() + 1 : 1);
            }
            row->setFileId(fileId);
            _database->update(*row);
        }

        //3.只提交会话表。网关收到成功响应后再通知文件服务更新 Excel 快捷入口。
        trans.commit();
        INF("聊天会话关联完成: chatSessionId={}, fileId={}", info._chatSessionId, fileId);
    } catch (const odb::exception&) {
        ERR("保存文件关联失败: chatSessionId={}, fileId={}", info._chatSessionId, fileId);
        throw Chat2DataException(ErrorCode::AI_MYSQL_ERROR);
    }
}

bool ChatSessionData::deleteChatSessionById(const ChatSessionInfo& info) {
    try {
        //1.与关联请求使用相同的加锁顺序。如果刚被绑定，旧请求必须重新读取后再删。
        odb::transaction trans(_database->begin());
        std::shared_ptr<FileInfoEntity> file;
        if (!info._fileId.empty() && info._sessionType == "excel") {
            file = lockFile(*_database, info, info._fileId);
        }
        std::shared_ptr<ChatSessionEntity> row = _database->query_one<ChatSessionEntity>(
            (SessionQuery::chatSessionId == info._chatSessionId) + " FOR UPDATE");
        if (!row) {
            trans.commit();
            return false;
        }
        if (row->getUserId() != info._userId || row->getFileId() != info._fileId) {
            throw Chat2DataException(ErrorCode::AI_FILE_MISMATCH);
        }

        //2.删除旧会话不能清空另一会话已建立的映射，也不会删除文件或关闭数据库连接。
        if (file && file->getChatSessionId() == info._chatSessionId) {
            file->setChatSessionId("");
            _database->update(*file);
        }
        _database->erase(*row);
        trans.commit();
        INF("聊天会话元数据删除完成: chatSessionId={}", info._chatSessionId);
        return true;
    } catch (const odb::exception&) {
        ERR("删除聊天会话失败: chatSessionId={}", info._chatSessionId);
        throw Chat2DataException(ErrorCode::AI_MYSQL_ERROR);
    }
}

void ChatSessionData::updateChatSessionCache(const ChatSessionInfo& info) {
    try {
        //1.每个 Hash 字段单独编码成 JSON，连接信息按原始字符串保存。
        const std::string key = "chat_session:" + info._chatSessionId;
        Json::Value json(Json::objectValue);
        json["chatSessionId"] = info._chatSessionId;
        json["userId"] = info._userId;
        json["title"] = info._title;
        json["createdAt"] = static_cast<Json::Int64>(info._createdAt);
        json["updatedAt"] = static_cast<Json::Int64>(info._updatedAt);
        json["messageCount"] = info._messageCount;
        json["model"] = info._model;
        json["fileId"] = info._fileId;
        json["sessionType"] = info._sessionType;
        json["dbConnectionInfo"] = info._dbConnectionInfo;
        std::unordered_map<std::string, std::string> fields;
        for (const std::string& name : json.getMemberNames()) {
            if (!bitejson::serialize(json[name], &fields[name])) {
                throw Chat2DataException(ErrorCode::AI_JSON_ERROR);
            }
        }

        //2.在同一个 Redis 事务中替换旧记录并设置固定三天的有效期，逐项检查执行结果。
        constexpr int TTL_SECONDS = 3 * 24 * 60 * 60;
        auto transaction = _redis->transaction(true);
        transaction.del(key);//先清除原来的缓存
        transaction.hset(key, fields.begin(), fields.end());
        transaction.expire(key, TTL_SECONDS);
        auto replies = transaction.exec();
        for (std::size_t i = 0; i < replies.size(); ++i) {
            static_cast<void>(replies.get<long long>(i));
        }
    } catch (const sw::redis::Error&) {
        ERR("写入聊天缓存失败: chatSessionId={}", info._chatSessionId);
        throw Chat2DataException(ErrorCode::AI_REDIS_ERROR);
    }
}

std::optional<ChatSessionInfo> ChatSessionData::getChatSessionFromCache(const std::string& id) {
    try {
        //1.空 Hash 表示未命中，业务层决定是否回源。
        std::unordered_map<std::string, std::string> fields;
        _redis->hgetall("chat_session:" + id, std::inserter(fields, fields.end()));
        if (fields.empty()) {
            return std::nullopt;
        }

        //2.按统一写入格式解析字段，损坏的 JSON 不能当成未命中。
        Json::Value json(Json::objectValue);
        for (const std::pair<const std::string, std::string>& field : fields) {
            std::string error;
            if (!bitejson::unserialize(field.second, &json[field.first], &error)) {
                throw Chat2DataException(ErrorCode::AI_JSON_ERROR);
            }
        }
        ChatSessionInfo info;
        info._chatSessionId = json["chatSessionId"].asString();
        info._userId = json["userId"].asString();
        info._title = json["title"].asString();
        info._createdAt = json["createdAt"].asInt64();
        info._updatedAt = json["updatedAt"].asInt64();
        info._messageCount = json["messageCount"].asInt();
        info._model = json["model"].asString();
        info._fileId = json["fileId"].asString();
        info._sessionType = json["sessionType"].asString();
        info._dbConnectionInfo = json["dbConnectionInfo"].asString();
        return info;
    } catch (const sw::redis::Error&) {
        ERR("读取聊天缓存失败: chatSessionId={}", id);
        throw Chat2DataException(ErrorCode::AI_REDIS_ERROR);
    }
}

void ChatSessionData::deleteChatSessionCache(const std::string& id) {
    try {
        _redis->del("chat_session:" + id);
    } catch (const sw::redis::Error&) {
        ERR("删除聊天缓存失败: chatSessionId={}", id);
        throw Chat2DataException(ErrorCode::AI_REDIS_ERROR);
    }
}

}  // namespace aiService
