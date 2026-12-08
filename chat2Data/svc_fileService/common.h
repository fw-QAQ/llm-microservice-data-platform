#pragma once

#include <cstdint>
#include <string>

namespace fileService {

struct FileInfo {
    std::string _fileId;  // 业务文件 ID，不包含数据库主键。
    std::string _fileName;  // 通过入口校验的原始文件名，不编码或替换。
    std::int64_t _fileSize = 0;  // 原文件大小，单位字节。
    std::int64_t _uploadTime = 0;  // 上传时间，单位 Unix 秒。
    std::string _fileExt;  // 小写后缀，包含点，例如 .xlsx 或 .db。
    std::string _fdfsFileId;  // FastDFS 存储 ID，元数据阶段为空。
    std::string _userId;  // 文件所属用户 ID。
    std::string _chatSessionId;  // 聊天会话 ID，未关联及 SQLite 文件为空。
};

struct WorksheetInfo {
    std::string _fileId;  // 映射所属文件 ID。
    std::string _worksheetName;  // 保留 Excel 中的原始 worksheet 名称。
    std::string _dbTableName;  // 分配的表名；存储服务暂缓期间不表示物理表已创建。
};

}  // namespace fileService
