#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include <odb/core.hxx>

namespace fileService {

#pragma db object table("tbl_worksheet") pointer(std::shared_ptr)
class WorksheetEntity {
public:
    /** @brief 构造供 ODB 加载、数据层逐字段赋值的空实体。 */
    WorksheetEntity();

    /** @brief 获取数据库自增主键。 */
    std::uint64_t getId() const noexcept;

    /** @brief 获取所属文件 ID，SQL 生成阶段添加业务键级联外键。 */
    const std::string& getFileId() const noexcept;
    /** @brief 设置所属文件 ID，SQL 生成阶段添加业务键级联外键；参数由业务入口校验。 */
    void setFileId(const std::string& fileId);

    /** @brief 获取原始 worksheet 名称。 */
    const std::string& getWorksheetName() const noexcept;
    /** @brief 设置原始 worksheet 名称；参数由业务入口校验。 */
    void setWorksheetName(const std::string& worksheetName);

    /** @brief 获取分配给 worksheet 的数据库表名。 */
    const std::string& getDbTableName() const noexcept;
    /** @brief 设置分配给 worksheet 的数据库表名；参数由业务入口校验。 */
    void setDbTableName(const std::string& dbTableName);

private:
    friend class odb::access;

    #pragma db index("worksheet_fileId_i") member(_fileId)
    #pragma db index("worksheet_file_name_i") unique member(_fileId) member(_worksheetName)

    #pragma db id auto column("id") type("BIGINT UNSIGNED") not_null
    std::uint64_t _id = 0;  // 数据库自增主键。

    #pragma db column("fileId") type("VARCHAR(32)") not_null
    std::string _fileId;  // 所属文件 ID，SQL 生成阶段添加业务键级联外键。

    #pragma db column("worksheetName") type("VARCHAR(32)") not_null
    std::string _worksheetName;  // 原始 worksheet 名称。

    #pragma db column("dbTableName") type("VARCHAR(64)") not_null
    std::string _dbTableName;  // 分配给 worksheet 的数据库表名。

};

}  // namespace fileService
