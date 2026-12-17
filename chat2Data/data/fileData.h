#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../svc_fileService/common.h"

namespace odb { class database; }
namespace sw { namespace redis { class Redis; } }

namespace fileService {

// MySQL 与 Redis 方法各自独立，旁路缓存和写后删除由 FileBusiness 编排。
class FileData {
public:
    /**
     * @brief 创建文件数据访问对象，供文件业务读写 MySQL 文件记录和 Redis 文件缓存。
     * @throws chat2Data::Chat2DataException 传入的数据库或 Redis 对象为空时报 FILE_INVALID_ARGUMENT。
     */
    FileData(std::shared_ptr<odb::database> database, std::shared_ptr<sw::redis::Redis> redis);

    /**
     * @brief 保存文件基本信息，为文件上传、详情展示和文件列表查询提供数据库记录。
     * @param fileInfo 已经由业务入口校验的信息，空 FastDFS/聊天 ID 表示尚未上传/关联。
     * @note 按业务 fileId 更新或插入完整记录，更新保留自增主键及原用户归属，不访问缓存。
     * @throws chat2Data::Chat2DataException 唯一键冲突、归属变化或 MySQL 故障。
     */
    void saveFileInfo(const FileInfo& fileInfo);
    /**
     * @brief 根据文件 ID 查询数据库记录，供读取文件详情和处理上传失败后的清理使用。
     * @return 文件信息；正常未找到返回 nullopt。
     * @throws chat2Data::Chat2DataException MySQL 操作失败时报 FILE_MYSQL_ERROR。
     */
    std::optional<FileInfo> getFileInfoById(const std::string& fileId);
    /**
     * @brief 查询指定用户的全部文件记录，为页面文件列表提供数据。
     * @return 按上传时间和主键倒序排列的文件列表；没有记录时返回空列表。
     * @throws chat2Data::Chat2DataException MySQL 操作失败时报 FILE_MYSQL_ERROR。
     */
    std::vector<FileInfo> getFileListByUserId(const std::string& userId);
    /**
     * @brief 保存上传文件的 FastDFS ID，或在上传失败时清空该 ID，维护文件记录与原文件的关联。
     * @param fileId 文件的业务 ID。
     * @param fdfsFileId 上传后的存储 ID；空字符串表示清空该字段。
     * @return 更新成功返回 true；文件不存在或已有上传内容、不能再次填写新 ID 时返回 false。
     * @note 只修改文件记录的 FastDFS ID，保留文件名、用户及聊天会话等其他信息。
     * @throws chat2Data::Chat2DataException MySQL 操作失败时报 FILE_MYSQL_ERROR。
     */
    bool updateFastDfsFileId(const std::string& fileId, const std::string& fdfsFileId);
    /**
     * @brief 保存文件对应的聊天会话 ID，供文件列表跳转到最近绑定的 Excel 会话。
     * @note 锁定文件并核对 userId 和已提交的会话关联。较早的关联重试时保留最新入口。
     * @return 更新成功返回 true，文件不存在返回 false；数据库操作失败抛项目异常。
     */
    bool updateChatSessionId(const std::string& fileId, const std::string& chatSessionId,
                             const std::string& userId);
    /** @brief 查询文件关联的全部聊天 ID，供级联删除前通知 AI 服务。查询失败抛文件数据库异常。 */
    std::vector<std::string> getChatSessionIdsByFileId(const std::string& fileId);
    /**
     * @brief 删除文件数据库记录及工作表映射，供文件业务完成用户的删除操作。
     * @param expectedFdfsFileId 本次删除前读取的 FastDFS ID，用于确认文件内容未在此期间变化。
     * @note 数据库级联删除 worksheet 映射，本方法不操作 Redis 或 FastDFS。
     * @return 不存在或内容已变化为 false，提交删除为 true；后端故障抛异常。
     */
    bool deleteFileInfoById(const std::string& fileId, const std::string& expectedFdfsFileId);

    /**
     * @brief 将文件信息写入 Redis，供后续文件详情和归属查询优先读取缓存。
     * @note 键为 file:<ID>，Hash 各字段独立 JSON 编码，开启事务替换旧记录并设置三天有效期。
     *       Redis 或 JSON 操作失败抛项目异常。
     */
    void updateFileCache(const FileInfo& fileInfo);
    /**
     * @brief 从 Redis 查询指定文件的信息，供业务层优先通过缓存读取文件。
     * @return 缓存中的文件信息；未命中返回 nullopt，由业务层决定是否查询 MySQL。
     * @note 按统一格式解码，不延长缓存有效期；Redis 或 JSON 操作失败抛项目异常。
     */
    std::optional<FileInfo> getFileInfoFromCache(const std::string& fileId);
    /**
     * @brief 删除文件旧缓存，让文件信息变化后的查询重新读取数据库。
     * @note 使用 Redis++ del 删除指定键，缓存已不存在时正常返回。
     * @throws chat2Data::Chat2DataException Redis 操作失败时报 FILE_REDIS_ERROR。
     */
    void deleteFileCache(const std::string& fileId);

private:
    std::shared_ptr<odb::database> _database;  // 构建器注入的 ODB 句柄及连接池。
    std::shared_ptr<sw::redis::Redis> _redis;  // 构建器注入的 Redis++ 客户端及连接池。
    static constexpr int CACHE_TTL_SECONDS = 3 * 24 * 60 * 60;  // 固定三天，单位秒。
};

}  // namespace fileService
