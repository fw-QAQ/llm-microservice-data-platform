cmake_minimum_required(VERSION 3.16)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR AND NOT TARGET chat2Data::common)
    project(chat2DataDatabaseService LANGUAGES CXX)
    option(BUILD_TESTING "Build chat2Data tests" OFF)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}/chat2Data")
    return()
endif()

add_subdirectory(dbDriver)

find_package(Threads REQUIRED)
add_library(chat2_data_db_business STATIC dbConnMgr.cc dbBusiness.cc)
add_library(chat2Data::dbBusiness ALIAS chat2_data_db_business)
# 以 main.cc 所在的源码目录为基准，启动服务时的工作目录不影响下载位置。
target_compile_definitions(chat2_data_db_business PRIVATE
    DEFAULT_SQLITE_DIRECTORY="${CMAKE_CURRENT_SOURCE_DIR}/build/sqlite")
target_include_directories(chat2_data_db_business PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(chat2_data_db_business PUBLIC chat2Data::dbDriver chat2Data::proto Threads::Threads)
add_dependencies(chat2_data_db_business chat2_data_proto_codegen)
add_library(chat2_data_db_rpc STATIC dbServiceImpl.cc)
add_library(chat2Data::dbRpc ALIAS chat2_data_db_rpc)
target_link_libraries(chat2_data_db_rpc PUBLIC chat2Data::dbBusiness)
add_library(chat2_data_db_server STATIC dbServer.cc dbServerBuilder.cc)
add_library(chat2Data::dbServer ALIAS chat2_data_db_server)
target_link_libraries(chat2_data_db_server PUBLIC chat2Data::dbRpc Threads::Threads)
# 正式服务只从当前模块 main.cc 构建，测试不代替服务程序。
add_executable(db_service main.cc)
set_target_properties(db_service PROPERTIES OUTPUT_NAME dbService)
target_link_libraries(db_service PRIVATE chat2Data::dbServer)
foreach(target IN ITEMS chat2_data_db_business chat2_data_db_rpc chat2_data_db_server db_service)
    target_compile_features(${target} PUBLIC cxx_std_17)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
endforeach()
