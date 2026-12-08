#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../svc_fileService/common.h"

namespace odb { class database; }
namespace sw { namespace redis { class Redis; } }

namespace fileService {

class WorksheetData {
public:
    /**
     * @brief 创建工作表映射数据访问对象，供文件业务保存和查询工作表对应的数据库表名。
     * @throws chat2Data::Chat2DataException 传入的数据库或 Redis 对象为空时报 FILE_INVALID_ARGUMENT。
     */
    WorksheetData(std::shared_ptr<odb::database> database, std::shared_ptr<sw::redis::Redis> redis);
    /**
     * @brief 保存 Excel 工作表与数据库表名的对应关系，供后续预览和操作工作表数据时定位数据表。
     * @param fileId 所属文件的业务 ID。
     * @param worksheets 每项包含原始 worksheet 名称和已分配的数据库表名。
     * @throws chat2Data::Chat2DataException 父记录不存在、映射重复或 MySQL 故障。
     * @note 开启事务确认文件存在，再整体替换该文件的映射；空集合清空旧映射，失败回滚本次修改。
     *       保存期间其他删除请求会等本次操作完成后再继续；不创建数据表，不访问缓存或调用外部 RPC。
     */
    void saveWorksheets(const std::string& fileId, const std::vector<WorksheetInfo>& worksheets);
    /**
     * @brief 查询某个 Excel 文件的全部工作表映射，取得各工作表对应的数据库表名。
     * @return 在事务中查询到的完整映射列表；没有映射时返回空列表，MySQL 操作失败抛项目异常。
     */
    std::vector<WorksheetInfo> getWorksheetsByFileId(const std::string& fileId);
    /**
     * @brief 将工作表映射写入 Redis，供后续查询数据库表名时优先读取缓存。
     * @note 键为 worksheet:<ID>，Hash 字段为 fileId 和 worksheets(JSON 数组)，固定三天有效期。
     */
    void updateWorksheetCache(const std::string& fileId, const std::vector<WorksheetInfo>& worksheets);
    /**
     * @brief 从 Redis 查询某个文件的工作表映射，供业务层优先使用缓存定位数据库表名。
     * @return 未命中返回 nullopt，已缓存的空数组返回空 vector；Redis 或 JSON 操作失败抛项目异常。
     */
    std::optional<std::vector<WorksheetInfo>> getWorksheetsFromCache(const std::string& fileId);
    /**
     * @brief 删除工作表旧映射缓存，让映射变化或文件删除后的查询重新读取数据库。
     * @note 指定缓存已不存在时正常返回；Redis 操作失败抛 FILE_REDIS_ERROR。
     */
    void deleteWorksheetCache(const std::string& fileId);

private:
    std::shared_ptr<odb::database> _database;  // 与 FileData 共用的数据库对象及连接池。
    std::shared_ptr<sw::redis::Redis> _redis;  // 与 FileData 共用的 Redis++ 客户端。
    static constexpr int CACHE_TTL_SECONDS = 3 * 24 * 60 * 60;  // 固定三天，单位秒。
};

}  // namespace fileService
