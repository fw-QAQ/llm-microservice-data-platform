
cmake_minimum_required(VERSION 3.16)

project(bite_scaffold VERSION 1.0.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# 1. 收集需要打包的源文件
set(SCAFFOLD_SOURCES
    source/log.cc
    source/json_util.cc
    source/rpc.cc
    source/etcd.cc
    source/fdfs.cc
    source/redis.cc
    source/odb.cc
    source/mail.cc
    source/util.cc
)

# 2. 生成静态库
add_library(bite_scaffold STATIC ${SCAFFOLD_SOURCES})

# 添加带命名空间的别名
add_library(bite_scaffold::bite_scaffold ALIAS bite_scaffold)

# 3. 设置 C++ 标准
target_compile_features(bite_scaffold PUBLIC cxx_std_17)

# 4. 设置头文件搜索路径
target_include_directories(bite_scaffold PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/source>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

# 5. 检查第三方依赖
find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(JSONCPP REQUIRED IMPORTED_TARGET jsoncpp)

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/Finddepends.cmake)
bite_scaffold_find_depends()

target_link_libraries(bite_scaffold PUBLIC
    Threads::Threads
    PkgConfig::JSONCPP
    ${BITE_SCAFFOLD_DEP_TARGETS}
    ${CMAKE_DL_LIBS}
)

# 6. 当前容器中 ODB/MySQL 头文件的兼容处理
# 后续升级依赖后可以移除
target_compile_options(bite_scaffold PUBLIC
    -include mysql/plugin_auth_common.h
)

# 7. 设置静态库输出位置
set_target_properties(bite_scaffold PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/lib"
)

# 8. 安装头文件
install(
    DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/source/"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/bite_scaffold"
    FILES_MATCHING PATTERN "*.h"
)

# 9. 安装静态库
install(TARGETS bite_scaffold
    EXPORT bite_scaffoldTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
)

# 10. 安装第三方依赖查找模块
install(
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/cmake/Finddepends.cmake"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/bite_scaffold/modules"
)

# 11. 导出库目标
install(EXPORT bite_scaffoldTargets
    FILE bite_scaffoldTargets.cmake
    NAMESPACE bite_scaffold::
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/bite_scaffold"
)

# 12. 生成 CMake 包配置文件
configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/bite_scaffoldConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/bite_scaffoldConfig.cmake"
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/bite_scaffold"
)

# 13. 生成版本配置文件
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/bite_scaffoldConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}"
    COMPATIBILITY SameMajorVersion
)

# 14. 安装配置文件
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/bite_scaffoldConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/bite_scaffoldConfigVersion.cmake"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/bite_scaffold"
)
