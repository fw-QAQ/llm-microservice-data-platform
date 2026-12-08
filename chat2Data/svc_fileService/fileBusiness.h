#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "common.h"

namespace biterpc { class SvcChannels; }

namespace fileService {

class FileData;
class WorksheetData;

class FileBusiness {
public:
    /**
     * @brief 创建文件业务对象，为文件上传、下载、查询和删除提供数据访问及服务调用能力。
     * @param maxFileBytes 上传大小上限，默认 10 MiB，与前端限制一致；rpcTimeoutMs 单位毫秒。
     * @throws chat2Data::Chat2DataException 组件或运行限制无效时报 FILE_INVALID_ARGUMENT。
     * @note 连接由构建器创建，FastDFS 由宿主进程初始化；Excel RPC 只传 FastDFS ID，不创建本地解析副本。
     */
    FileBusiness(std::shared_ptr<FileData> fileData, std::shared_ptr<WorksheetData> worksheetData,
                 std::shared_ptr<biterpc::SvcChannels> serviceChannels,
                 const std::string& userServiceName = "userService",
                 const std::string& excelServiceName = "ExcelParserService",
                 std::size_t maxFileBytes = 10 * 1024 * 1024, int rpcTimeoutMs = 30000);

    /**
     * @brief 保存用户选择文件的基本信息，为后续上传文件内容生成文件 ID。
     * @param fileName 原始文件名，最多 64 个 UTF-8 码点，必须是单个文件名。
     * @param fileExt 接受 xlsx/.xlsx、db/.db，忽略大小写，须与文件名后缀一致；大小以字节计且大于零。
     * @return 新生成的文件业务 ID。
     * @note 普通接口的 userId 来自已经鉴权的网关，不在服务内重复验证登录会话。
     */
    std::string saveFileInfo(const std::string& userId, const std::string& fileName,
                             std::int64_t fileSize, const std::string& fileExt);
    /**
     * @brief 获取当前用户的指定文件详情，供页面展示文件基本信息。
     * @note 先读缓存，未命中时查询数据库并回填缓存。
     * @throws chat2Data::Chat2DataException 文件不存在、无权访问或后端操作失败。
     */
    FileInfo getFileInfo(const std::string& userId, const std::string& fileId);
    /**
     * @brief 保存并解析用户在智能 Excel 页面上传的文件，建立工作表与数据库表名的映射。
     * @param fileContent .xlsx 文件的二进制内容，字节数须与已登记的文件大小一致。
     * @note 不覆盖已上传内容；失败时尝试清除本次保存的 ID 并删除上传的文件，处理失败会记录日志。
     *       映射保存成功后，删除缓存失败不会撤销上传。
     *       TODO：通过数据库子服务创建动态数据表并写入解析结果。
     */
    void uploadFile(const std::string& userId, const std::string& fileId,
                    const std::string& fileContent, const std::string& requestId);
    /**
     * @brief 读取当前用户的原始文件内容，供用户下载文件。
     * @return 从 FastDFS 下载的完整二进制内容。
     * @throws chat2Data::Chat2DataException 文件不存在、无权访问、尚未上传或下载失败。
     */
    std::string downloadFile(const std::string& userId, const std::string& fileId);
    /**
     * @brief 删除用户指定的文件及工作表映射，使该文件从用户文件列表中移除。
     * @note 先删除 FastDFS 原文件，再删除数据库记录和缓存；MySQL 故障时保留记录以便重试。
     *       FastDFS 原文件已不存在也视为删除完成，各系统的操作分别执行。
     *       TODO：通过数据库子服务清理各工作表对应的动态数据表。
     */
    void deleteFile(const std::string& userId, const std::string& fileId);
    /**
     * @brief 获取当前用户的文件列表，为页面展示文件及关联的聊天会话提供信息。
     * @return 该用户全部已登记文件；没有文件时返回空列表，不创建额外列表缓存。
     */
    std::vector<FileInfo> getFileList(const std::string& userId);
    /**
     * @brief 为智能 Excel 页面提供工作表数据的分页预览。
     * @param pageNumber 页码，从 1 开始；0 使用默认第 1 页。
     * @param pageSize 每页行数，范围 1 到 1000；0 使用默认 50 行。
     * @note TODO：接入数据库子服务；当前校验文件归属、类型、上传情况及分页参数后，
     *       抛出 FILE_DEPENDENCY_NOT_READY，尚不返回预览数据。
     */
    void previewExcel(const std::string& userId, const std::string& fileId, int pageNumber, int pageSize);
    /**
     * @brief 将文件与聊天会话关联，为点击聊天会话列表项后跳转到智能 Excel 页面提供文件对应关系。
     * @param chatSessionId 要关联的聊天会话 ID，与用户登录 sessionId 不同。
     * @note TODO：接入 AI 子服务验证聊天会话归属并建立关联，再保存文件的聊天会话 ID、删除旧缓存。
     *       当前校验文件归属、类型、上传情况及聊天会话 ID 后，抛出 FILE_DEPENDENCY_NOT_READY，尚不保存关联。
     */
    void handleFileChatSessionMap(const std::string& userId, const std::string& fileId,
                                  const std::string& chatSessionId);
    /**
     * @brief 保存用户在智能 DB 页面上传的 SQLite 文件，供后续连接和操作该数据库使用。
     * @return 新生成的文件 ID；文件信息按 .db 内容的实际字节数保存，不调用 Excel 解析接口。
     */
    std::string uploadSQLiteFile(const std::string& userId, const std::string& fileName,
                                 const std::string& fileContent);
    /**
     * @brief 获取 SQLite 文件的 FastDFS ID，供数据库子服务下载原文件后连接数据库。
     * @param sessionId 用户登录会话 ID，用于向用户服务查询身份并核对文件归属。
     * @return .db 原文件的 FastDFS ID，不返回本地路径或文件内容。
     */
    std::string getSQLiteFile(const std::string& sessionId, const std::string& fileId,
                              const std::string& requestId);
    /**
     * @brief 获取 Excel 各工作表对应的数据库表名，供后续查询和处理工作表数据时使用。
     * @note 根据登录会话核对文件归属，先读映射缓存，未命中时查数据库并回填缓存。
     *       TODO：接入数据库子服务创建动态表；当前返回已保存的预分配表名。
     */
    std::vector<std::string> getWorksheetDBTables(const std::string& sessionId, const std::string& fileId,
                                                 const std::string& requestId);

private:
    /**
     * @brief 读取文件并核对所属用户，供上传、下载、删除等业务确认用户有权操作该文件。
     * @note 先读缓存，未命中时查数据库并回填缓存。
     * @throws chat2Data::Chat2DataException 文件不存在、无权访问或后端操作失败。
     */
    FileInfo getOwnedFile(const std::string& userId, const std::string& fileId);
    /**
     * @brief 根据登录会话取得用户 ID，供未携带 user_id 的内部文件接口确认调用者身份。
     * @note 调用用户服务 IsSessionValid；传入用户登录 sessionId，与聊天会话 ID 不同。
     * @throws chat2Data::Chat2DataException 会话无效或用户服务调用失败。
     */
    std::string resolveUserId(const std::string& sessionId, const std::string& requestId);
    /**
     * @brief 在文件信息或工作表映射变化后删除旧缓存，让后续查询重新读取数据库。
     * @note 文件缓存和映射缓存分别尝试删除，某一项失败仍继续处理另一项。
     * @throws chat2Data::Chat2DataException 任一缓存删除失败时报 FILE_CACHE_INVALIDATION_ERROR。
     */
    void invalidateCaches(const std::string& fileId);

    std::shared_ptr<FileData> _fileData;  // 文件元数据数据库与缓存操作。
    std::shared_ptr<WorksheetData> _worksheetData;  // worksheet 映射数据库与缓存操作。
    std::shared_ptr<biterpc::SvcChannels> _serviceChannels;  // 服务发现维护的线程安全信道管理器。
    std::string _userServiceName;  // 内部接口解析登录会话时调用的用户服务。
    std::string _excelServiceName;  // 根据 FastDFS ID 解析工作簿的服务。
    std::size_t _maxFileBytes;  // 上传附件大小上限，单位字节。
    int _rpcTimeoutMs;  // 依赖 RPC 超时，单位毫秒；写操作不重试
};

}  // namespace fileService
