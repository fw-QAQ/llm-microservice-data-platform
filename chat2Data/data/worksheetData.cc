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

#include "errorHandler.h"
#include "fileInfoEntity-odb.hxx"
#include "worksheetData.h"
#include "worksheetEntity-odb.hxx"

namespace fileService {

WorksheetData::WorksheetData(std::shared_ptr<odb::database> database, std::shared_ptr<sw::redis::Redis> redis)
    : _database(std::move(database)), _redis(std::move(redis)) {
    if (!_database || !_redis) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_INVALID_ARGUMENT);
    }
}

void WorksheetData::saveWorksheets(const std::string& fileId, const std::vector<WorksheetInfo>& worksheets) {
    try {
        //1.开启事务，确认文件仍然存在
        odb::transaction trans(_database->begin());
        auto file = _database->query_one<FileInfoEntity>(
            (odb::query<FileInfoEntity>::fileId == fileId) + " FOR UPDATE");
        if (!file) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_NOT_FOUND);
        }

        //2.依次插入需要的数据；后续任意插入失败会连同删除一起回滚
        _database->erase_query<WorksheetEntity>(odb::query<WorksheetEntity>::fileId == fileId);
        for (const auto& worksheetInfo : worksheets) {
            WorksheetEntity worksheet;
            worksheet.setFileId(fileId);
            worksheet.setWorksheetName(worksheetInfo._worksheetName);
            worksheet.setDbTableName(worksheetInfo._dbTableName);
            _database->persist(worksheet);
        }

        //3.提交后才记录成功
        trans.commit();
        INF("worksheet映射保存完成: fileId={}, count={}", fileId, worksheets.size());
    } catch (const odb::mysql::database_exception& error) {
        ERR("保存worksheet映射失败: fileId={}, reason={}", fileId, error.what());
        if (error.error() == ER_DUP_ENTRY) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_DUPLICATE_DATA);
        }
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_MYSQL_ERROR);
    } catch (const odb::exception& error) {
        ERR("保存worksheet映射失败: fileId={}, reason={}", fileId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_MYSQL_ERROR);
    }
}

std::vector<WorksheetInfo> WorksheetData::getWorksheetsByFileId(const std::string& fileId) {
    try {
        //1.在有效事务中读完结果，按主键保留批量插入时的工作簿顺序
        odb::transaction trans(_database->begin());
        auto worksheets = _database->query<WorksheetEntity>(
            (odb::query<WorksheetEntity>::fileId == fileId) + " ORDER BY id");
            //遍历每个odb的映射对象，转换为业务层的对象然后返还出去
        std::vector<WorksheetInfo> worksheetList;
        for (const auto& worksheet : worksheets) {
            WorksheetInfo worksheetInfo;
            worksheetInfo._fileId = worksheet.getFileId();
            worksheetInfo._worksheetName = worksheet.getWorksheetName();
            worksheetInfo._dbTableName = worksheet.getDbTableName();
            worksheetList.push_back(std::move(worksheetInfo));
        }

        //2.提交查询事务；无映射是正常空集合
        trans.commit();
        return worksheetList;
    } catch (const odb::exception& error) {
        ERR("查询worksheet映射失败: fileId={}, reason={}", fileId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_MYSQL_ERROR);
    }
}

void WorksheetData::updateWorksheetCache(const std::string& fileId,
                                       const std::vector<WorksheetInfo>& worksheets) {
    try {
        //1.生成键，使用数组保存有序映射；空数组也是可以命中的有效记录
        const std::string key = "worksheet:" + fileId;
        //组织json格式
        Json::Value worksheetJson(Json::objectValue);
        worksheetJson["fileId"] = fileId;
        worksheetJson["worksheets"] = Json::Value(Json::arrayValue);
        for (const auto& worksheet : worksheets) {
            Json::Value entry(Json::objectValue);
            entry["worksheetName"] = worksheet._worksheetName;
            entry["dbTableName"] = worksheet._dbTableName;
            worksheetJson["worksheets"].append(entry);
        }

        //2.逐 Hash 字段 JSON 编码，与读取接口使用相同格式
        std::unordered_map<std::string, std::string> fields;
        for (const auto& name : worksheetJson.getMemberNames()) {
            std::string encoded;
            if (!bitejson::serialize(worksheetJson[name], &encoded)) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_JSON_ERROR);
            }
            fields.emplace(name, encoded);
        }

        //3.事务替换旧 Hash 并设置三天 TTL，读取每条回复以报告命令错误
        auto transaction = _redis->transaction(true);
        transaction.del(key);
        transaction.hset(key, fields.begin(), fields.end());
        transaction.expire(key, CACHE_TTL_SECONDS);
        auto replies = transaction.exec();
        for (std::size_t index = 0; index < replies.size(); ++index) {
            static_cast<void>(replies.get<long long>(index));
        }
    } catch (const sw::redis::Error& error) {
        ERR("写入worksheet缓存失败: fileId={}, reason={}", fileId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_REDIS_ERROR);
    }
}

std::optional<std::vector<WorksheetInfo>> WorksheetData::getWorksheetsFromCache(const std::string& fileId) {
    try {
        //1.读取 Hash，未命中不回源，不刷新 TTL
        const std::string key = "worksheet:" + fileId;
        std::unordered_map<std::string, std::string> fields;
        _redis->hgetall(key, std::inserter(fields, fields.end()));
        if (fields.empty()) {
            return std::nullopt;
        }

        //2.统一写入的字段结构，仅处理 JSON 解析失败
        Json::Value worksheetJson(Json::objectValue);
        for (const auto& field : fields) {
            std::string error;
            if (!bitejson::unserialize(field.second, &worksheetJson[field.first], &error)) {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_CACHE_FORMAT_ERROR);
            }
        }
        std::vector<WorksheetInfo> worksheets;
        for (const auto& entry : worksheetJson["worksheets"]) {
            WorksheetInfo worksheetInfo;
            worksheetInfo._fileId = worksheetJson["fileId"].asString();
            worksheetInfo._worksheetName = entry["worksheetName"].asString();
            worksheetInfo._dbTableName = entry["dbTableName"].asString();
            worksheets.push_back(std::move(worksheetInfo));
        }
        return worksheets;
    } catch (const sw::redis::Error& error) {
        ERR("读取worksheet缓存失败: fileId={}, reason={}", fileId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_REDIS_ERROR);
    }
}

void WorksheetData::deleteWorksheetCache(const std::string& fileId) {
    try {
        //1.仅删除该文件的映射缓存，已不存在也正常返回
        _redis->del("worksheet:" + fileId);
    } catch (const sw::redis::Error& error) {
        ERR("删除worksheet缓存失败: fileId={}, reason={}", fileId, error.what());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::FILE_REDIS_ERROR);
    }
}

}  // namespace fileService
