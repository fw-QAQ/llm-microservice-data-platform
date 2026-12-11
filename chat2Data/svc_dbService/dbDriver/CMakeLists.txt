find_package(PkgConfig REQUIRED)
pkg_check_modules(DB_MYSQL REQUIRED mysqlclient)
find_package(SQLite3 REQUIRED)
find_package(Threads REQUIRED)

add_library(chat2_data_db_driver STATIC
    databaseSchema.cc sqlValidator.cc mysqlDatabase.cc sqliteDatabase.cc databaseFactory.cc)
add_library(chat2Data::dbDriver ALIAS chat2_data_db_driver)
target_compile_features(chat2_data_db_driver PUBLIC cxx_std_17)
set_target_properties(chat2_data_db_driver PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(chat2_data_db_driver PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# 当前安装同时保留 mysql/mysql 下的旧头；使用 <mysql/mysql.h> 的父目录，避免
# pkg-config 的 /usr/include/mysql 使脚手架预包含头误命中旧认证头。仅传播其链接依赖。
get_filename_component(DB_MYSQL_HEADER_PARENT "${DB_MYSQL_INCLUDEDIR}" DIRECTORY)
target_include_directories(chat2_data_db_driver SYSTEM PUBLIC "${DB_MYSQL_HEADER_PARENT}")
target_link_libraries(chat2_data_db_driver PUBLIC
    chat2Data::common bite_scaffold::bite_scaffold SQLite::SQLite3
    ${DB_MYSQL_LINK_LIBRARIES} Threads::Threads)
