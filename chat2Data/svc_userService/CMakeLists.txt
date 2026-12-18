cmake_minimum_required(VERSION 3.16)

# 可从用户服务目录配置；引入已有模块根构建，复用公共代码、ODB 和 Proto 生成规则。
# 再次由根目录进入本文件时 common 已存在，因此不会递归配置。
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR AND NOT TARGET chat2Data::common)
    project(chat2DataUserService LANGUAGES CXX)
    option(BUILD_TESTING "Build chat2Data tests" OFF)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}/chat2Data")
    return()
endif()

find_package(bite_scaffold CONFIG REQUIRED)
find_package(Threads REQUIRED)

# bcrypt 使用容器已安装的 libxcrypt，复用脚手架传递的 OpenSSL/日志/数据库依赖。
find_path(CRYPT_INCLUDE_DIR NAMES crypt.h)
find_library(CRYPT_LIBRARY NAMES crypt)
if(NOT CRYPT_INCLUDE_DIR OR NOT CRYPT_LIBRARY)
    message(FATAL_ERROR "libxcrypt development headers and library are required")
endif()

add_library(chat2_data_user_business STATIC sessionManager.cc userBusiness.cc)
add_library(chat2Data::userBusiness ALIAS chat2_data_user_business)
add_dependencies(chat2_data_user_business chat2_data_proto_codegen)
target_compile_features(chat2_data_user_business PUBLIC cxx_std_17)
set_target_properties(chat2_data_user_business PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(chat2_data_user_business PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(chat2_data_user_business PRIVATE "${CRYPT_INCLUDE_DIR}")
target_link_libraries(chat2_data_user_business PUBLIC chat2Data::data chat2Data::proto PRIVATE "${CRYPT_LIBRARY}")

# RPC 接口只接收外部构造的业务对象，由服务器构建器完成依赖组装。
add_library(chat2_data_user_rpc STATIC userServiceImpl.cc)
add_library(chat2Data::userRpc ALIAS chat2_data_user_rpc)
add_dependencies(chat2_data_user_rpc chat2_data_proto_codegen)
target_compile_features(chat2_data_user_rpc PUBLIC cxx_std_17)
set_target_properties(chat2_data_user_rpc PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(chat2_data_user_rpc PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(chat2_data_user_rpc PUBLIC chat2Data::userBusiness chat2Data::proto)

# 生命周期与构建器单独成库，供主程序和 gtest 复用。
add_library(chat2_data_user_server STATIC userServer.cc userServerBuilder.cc)
add_library(chat2Data::userServer ALIAS chat2_data_user_server)
target_compile_features(chat2_data_user_server PUBLIC cxx_std_17)
set_target_properties(chat2_data_user_server PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(chat2_data_user_server PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(chat2_data_user_server PUBLIC
    chat2Data::userRpc bite_scaffold::bite_scaffold Threads::Threads)

add_executable(user_service main.cc)
target_compile_features(user_service PRIVATE cxx_std_17)
set_target_properties(user_service PROPERTIES CXX_EXTENSIONS OFF OUTPUT_NAME userService)
target_link_libraries(user_service PRIVATE chat2Data::userServer)
