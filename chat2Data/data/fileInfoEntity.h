#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include <odb/core.hxx>

namespace fileService {

#pragma db object table("tbl_fileInfo") pointer(std::shared_ptr)
class FileInfoEntity {
public:
    /** @brief 构造供 ODB 加载、数据层逐字段赋值的空实体。 */
    FileInfoEntity();

    /** @brief 获取数据库自增主键。 */
    std::uint64_t getId() const noexcept;

    /** @brief 获取唯一业务文件 ID。 */
    const std::string& getFileId() const noexcept;
    /** @brief 设置唯一业务文件 ID；参数由业务入口校验。 */
    void setFileId(const std::string& fileId);

    /** @brief 获取文件大小，单位字节。 */
    std::uint64_t getFileSize() const noexcept;
    /** @brief 设置文件大小，单位字节；参数由业务入口校验。 */
    void setFileSize(std::uint64_t fileSize) noexcept;

    /** @brief 获取上传时间，单位 Unix 秒。 */
    std::uint64_t getUploadTime() const noexcept;
    /** @brief 设置上传时间，单位 Unix 秒；参数由业务入口校验。 */
    void setUploadTime(std::uint64_t uploadTime) noexcept;

    /** @brief 获取原始文件名。 */
    const std::string& getFileName() const noexcept;
    /** @brief 设置原始文件名；参数由业务入口校验。 */
    void setFileName(const std::string& fileName);

    /** @brief 获取统一的小写后缀，包含点。 */
    const std::string& getFileExt() const noexcept;
    /** @brief 设置统一的小写后缀，包含点；参数由业务入口校验。 */
    void setFileExt(const std::string& fileExt);

    /** @brief 获取FastDFS ID，尚未上传内容时为空。 */
    const std::string& getFdfsFileId() const noexcept;
    /** @brief 设置FastDFS ID，尚未上传内容时为空；参数由业务入口校验。 */
    void setFdfsFileId(const std::string& fdfsFileId);

    /** @brief 获取文件所属用户 ID。 */
    const std::string& getUserId() const noexcept;
    /** @brief 设置文件所属用户 ID；参数由业务入口校验。 */
    void setUserId(const std::string& userId);

    /** @brief 获取聊天会话 ID，未关联或 SQLite 文件为空。 */
    const std::string& getChatSessionId() const noexcept;
    /** @brief 设置聊天会话 ID，未关联或 SQLite 文件为空；参数由业务入口校验。 */
    void setChatSessionId(const std::string& chatSessionId);

private:
    friend class odb::access;

    #pragma db index("fileInfo_userId_i") member(_userId)

    #pragma db id auto column("id") type("BIGINT UNSIGNED") not_null
    std::uint64_t _id = 0;  // 数据库自增主键。

    #pragma db unique column("fileId") type("VARCHAR(32)") not_null
    std::string _fileId;  // 唯一业务文件 ID。

    #pragma db column("fileSize") type("BIGINT UNSIGNED") not_null
    std::uint64_t _fileSize = 0;  // 文件大小，单位字节。

    #pragma db column("uploadTime") type("BIGINT UNSIGNED") not_null
    std::uint64_t _uploadTime = 0;  // 上传时间，单位 Unix 秒。

    #pragma db column("fileName") type("VARCHAR(64)") not_null
    std::string _fileName;  // 原始文件名。

    #pragma db column("fileExt") type("VARCHAR(8)") not_null
    std::string _fileExt;  // 统一的小写后缀，包含点。

    #pragma db column("fdfsFileId") type("VARCHAR(64)") not_null
    std::string _fdfsFileId;  // FastDFS ID，尚未上传内容时为空。

    #pragma db column("userId") type("VARCHAR(32)") not_null
    std::string _userId;  // 文件所属用户 ID。

    #pragma db column("chatSessionId") type("VARCHAR(32)") not_null
    std::string _chatSessionId;  // 聊天会话 ID，未关联或 SQLite 文件为空。

};

}  // namespace fileService
