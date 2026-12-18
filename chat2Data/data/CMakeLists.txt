# 本目录使用 add_custom_command 等常规命令，最低要求 CMake 3.16。
cmake_minimum_required(VERSION 3.16)

# 支持在 data 目录单独运行 cmake，也支持由上级 add_subdirectory(data) 引入。
# CMAKE_SOURCE_DIR 是本次构建入口，CMAKE_CURRENT_SOURCE_DIR 是当前 CMake 文件所在目录。
# 只有 data 本身是入口时才创建项目；作为子目录时沿用上级项目。
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(chat2DataEntities LANGUAGES CXX)
endif()

# 1. 查找 ODB 编译器及运行时库。
# ODB_COMPILER 保存 odb 程序的完整路径；它负责读取实体头文件并生成数据库操作代码。
# 如果程序不在 PATH 中，可以配置 -DODB_COMPILER=/实际路径/odb。
find_program(ODB_COMPILER NAMES odb)
if(NOT ODB_COMPILER)
    message(FATAL_ERROR "ODB compiler was not found; set ODB_COMPILER")
endif()

# pkg-config 根据已安装的 libodb-mysql.pc 获取库目录、链接库和必要的编译参数。
# IMPORTED_TARGET 创建 PkgConfig::ODB_MYSQL，后面直接链接它即可复用这些依赖信息。
find_package(PkgConfig REQUIRED)
pkg_check_modules(ODB_MYSQL REQUIRED IMPORTED_TARGET libodb-mysql)

# 2. 指定文档要求的生成目录。
# ODB 代码放在 data/odb，建表 SQL 放在 data/sql；编译中间文件仍在 CMake 构建目录。
# CMAKE_CURRENT_SOURCE_DIR 指当前 data 目录，因此从上级或本目录构建时路径都正确。
set(ODB_CODE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/odb")
set(ODB_SQL_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/sql")

# 保存需要映射的实体名称；新增实体时只需在此列表中添加名称，不带扩展名。
set(ENTITY_NAMES
    userEntity
    sessionEntity
    fileInfoEntity
    worksheetEntity
    chatSessionEntity
)

# 保存所有手写 .cc 和生成 .cxx 源文件，以及代码生成目标依赖的全部输出文件。
set(ENTITY_SOURCES)
set(ODB_GENERATED_FILES)

# 3. 按实体名称列表逐一生成 ODB 文件，同时收集实体库需要编译的源文件。
foreach(entity ${ENTITY_NAMES})
    set(ENTITY_SCHEMA_OPTIONS)
    set(ENTITY_SCHEMA_DEPENDENCIES)
    if(entity STREQUAL "fileInfoEntity" OR entity STREQUAL "worksheetEntity" OR entity STREQUAL "chatSessionEntity")
        # 新增固定表供人工部署，只生成创建语句，不混入删除已有表的语句。
        list(APPEND ENTITY_SCHEMA_OPTIONS --omit-drop)
    endif()
    if(entity STREQUAL "chatSessionEntity")
        list(APPEND ENTITY_SCHEMA_OPTIONS --sql-epilogue-file "${ODB_SQL_DIRECTORY}/chatSessionForeignKey.sql.in")
        list(APPEND ENTITY_SCHEMA_DEPENDENCIES "${ODB_SQL_DIRECTORY}/chatSessionForeignKey.sql.in")
    endif()
    if(entity STREQUAL "worksheetEntity")
        # 字符串业务键不是 ODB 对象主键，通过编译器扩展点生成实际级联外键。
        list(APPEND ENTITY_SCHEMA_OPTIONS --sql-epilogue-file "${ODB_SQL_DIRECTORY}/worksheetForeignKey.sql.in")
        list(APPEND ENTITY_SCHEMA_DEPENDENCIES "${ODB_SQL_DIRECTORY}/worksheetForeignKey.sql.in")
    endif()
    add_custom_command(
        # OUTPUT 列出本次命令生成的所有文件。
        # 文件缺失或 DEPENDS 中的头文件更新时，构建系统会重新执行这条规则。
        OUTPUT
            "${ODB_CODE_DIRECTORY}/${entity}-odb.cxx"
            "${ODB_CODE_DIRECTORY}/${entity}-odb.hxx"
            "${ODB_CODE_DIRECTORY}/${entity}-odb.ixx"
            "${ODB_SQL_DIRECTORY}/${entity}.sql"

        # 使用 cmake -E 创建目录，避免依赖特定 shell 的 mkdir 写法。
        COMMAND ${CMAKE_COMMAND} -E make_directory
            "${ODB_CODE_DIRECTORY}" "${ODB_SQL_DIRECTORY}"

        # --database mysql：生成 MySQL 对应的持久化操作代码。
        # --std c++17：以项目既有 C++17 标准解析实体。
        # --generate-query：生成按字段查询所需的 odb::query 支持代码。
        # --generate-schema、--schema-format sql：生成独立的建表 SQL 文件。
        # ODB 生成文件使用默认后缀：.cxx（源文件）、.hxx（声明）、.ixx（内联定义）。
        # --output-dir：指定代码输出目录；最后一个参数是待解析的实体头文件。
        COMMAND "${ODB_COMPILER}"
            --database mysql
            --std c++17
            --generate-query
            --generate-schema
            --schema-format sql
            ${ENTITY_SCHEMA_OPTIONS}
            --output-dir "${ODB_CODE_DIRECTORY}"
            "${CMAKE_CURRENT_SOURCE_DIR}/${entity}.h"

        # ODB 会先将 SQL 和代码写入同一目录，再用 rename 将 SQL 移到 data/sql。
        COMMAND ${CMAKE_COMMAND} -E rename
            "${ODB_CODE_DIRECTORY}/${entity}.sql"
            "${ODB_SQL_DIRECTORY}/${entity}.sql"

        # 实体头文件或公共状态枚举发生变化时，重新生成 ODB 代码与 SQL。
        DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/${entity}.h"
            "${CMAKE_CURRENT_SOURCE_DIR}/../svc_userService/common.h"
            ${ENTITY_SCHEMA_DEPENDENCIES}

        # COMMENT 是构建时显示的提示；VERBATIM 保证带空格的路径作为完整参数传递。
        COMMENT "Generating MySQL ODB mapping and SQL for ${entity}"
        VERBATIM
    )

    # APPEND 将当前实体的生成文件追加到列表，不覆盖前一个实体的文件。
    list(APPEND ODB_GENERATED_FILES
        "${ODB_CODE_DIRECTORY}/${entity}-odb.cxx"
        "${ODB_CODE_DIRECTORY}/${entity}-odb.hxx"
        "${ODB_CODE_DIRECTORY}/${entity}-odb.ixx"
        "${ODB_SQL_DIRECTORY}/${entity}.sql"
    )
    # 收集当前实体的手写实现和生成代码，后面统一交给 add_library 编译。
    list(APPEND ENTITY_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/${entity}.cc"
        "${ODB_CODE_DIRECTORY}/${entity}-odb.cxx"
    )
endforeach()

# 4. 提供独立的代码生成目标。
# 构建 chat2_data_odb_codegen 时，只执行上面的生成规则。
add_custom_target(chat2_data_odb_codegen DEPENDS ${ODB_GENERATED_FILES})

# 5. 将手写实体实现和 ODB 生成的数据库操作代码编译为一个静态库。
# 头文件和 .ixx 文件由对应源文件包含，不需要再作为独立源文件编译。
add_library(chat2_data_entities STATIC ${ENTITY_SOURCES})

# 保留项目统一使用的别名，其他模块可通过 chat2Data::entities 链接此库。
add_library(chat2Data::entities ALIAS chat2_data_entities)

# 编译实体库之前，先生成所有 ODB 文件，避免并行构建时找不到生成的头文件。
add_dependencies(chat2_data_entities chat2_data_odb_codegen)

# PUBLIC 表示本库及链接本库的模块都需要 C++17，关闭编译器特有的语言扩展。
target_compile_features(chat2_data_entities PUBLIC cxx_std_17)
set_target_properties(chat2_data_entities PROPERTIES CXX_EXTENSIONS OFF)

# 导出实体头文件和生成头文件的查找目录，调用方无需手动重复添加这些路径。
target_include_directories(chat2_data_entities PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${ODB_CODE_DIRECTORY}"
)

# 链接 ODB MySQL 运行时库，并向调用方传递其依赖。
target_link_libraries(chat2_data_entities PUBLIC PkgConfig::ODB_MYSQL)

# 6. 沿用当前容器的 GCC/Clang 编译方式处理两个已有的头文件兼容问题。
# -Wno-unknown-pragmas：允许普通 C++ 编译器忽略 ODB 专用的 #pragma db；
# ODB 编译器仍会通过上面的独立命令读取这些注解，因此实体头文件无需逐条 #ifdef。
# -include：在编译源文件前先包含 MySQL 认证公共头，补齐 net_async_status 等声明。
# 该处理与现有 bite_scaffold 一致，用于当前容器中版本混用的 MySQL 开发头文件。
# SHELL: 将 -include 和其头文件参数作为一组，避免与调用方的选项合并时被拆散。
# 使用 PUBLIC 是因为调用方包含生成的 ODB 头文件时也需要相同的兼容选项。
target_compile_options(chat2_data_entities PUBLIC
    -Wno-unknown-pragmas
    "SHELL:-include mysql/plugin_auth_common.h"
)

# 从模块根目录构建时，增加数据访问库；单独配置 data 仍可生成和编译实体库。
if(TARGET chat2Data::common)
    find_package(bite_scaffold CONFIG REQUIRED)
    add_library(chat2_data_access STATIC userData.cc sessionData.cc verifyCodeData.cc fileData.cc worksheetData.cc
        chatSessionData.cc)
    add_library(chat2Data::data ALIAS chat2_data_access)
    target_compile_features(chat2_data_access PUBLIC cxx_std_17)
    set_target_properties(chat2_data_access PROPERTIES CXX_EXTENSIONS OFF)
    target_include_directories(chat2_data_access PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/../svc_userService"
    )
    target_link_libraries(chat2_data_access PUBLIC
        chat2Data::entities chat2Data::common bite_scaffold::bite_scaffold
    )
endif()
