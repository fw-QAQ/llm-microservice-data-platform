cmake_minimum_required(VERSION 3.16)
project(GatewayService LANGUAGES CXX)

find_package(bite_scaffold CONFIG REQUIRED)
find_package(Threads REQUIRED)
# 根构建复用既有 Proto 目标；从网关目录独立配置时也生成并链接相同的用户、文件和数据库 RPC 协议。
if(NOT TARGET chat2Data::proto)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../proto" "${CMAKE_CURRENT_BINARY_DIR}/proto")
endif()
find_package(httplib CONFIG QUIET)
if(NOT TARGET httplib::httplib)
    find_path(CPP_HTTPLIB_INCLUDE_DIR NAMES httplib.h)
    if(NOT CPP_HTTPLIB_INCLUDE_DIR)
        message(FATAL_ERROR "cpp-httplib headers were not found; set CPP_HTTPLIB_INCLUDE_DIR")
    endif()
    add_library(gateway_httplib INTERFACE)
    target_include_directories(gateway_httplib SYSTEM INTERFACE ${CPP_HTTPLIB_INCLUDE_DIR})
    target_link_libraries(gateway_httplib INTERFACE Threads::Threads)
    add_library(httplib::httplib ALIAS gateway_httplib)
endif()

# 接口层与服务器生命周期分开构建，主程序通过服务器库复用构建器。
add_library(gateway_service_impl STATIC gatewayServiceImpl.cc)
add_library(GatewayService::impl ALIAS gateway_service_impl)
target_compile_features(gateway_service_impl PUBLIC cxx_std_17)
set_target_properties(gateway_service_impl PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(gateway_service_impl PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(gateway_service_impl PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../common")
# 直接依赖数据库协议生成目标，独立构建也要在接口层编译前准备好 dbService.pb.h。
add_dependencies(gateway_service_impl generate_userService_proto generate_fileService_proto generate_dbService_proto
    generate_excelParseService_proto)
target_link_libraries(gateway_service_impl PUBLIC
    httplib::httplib bite_scaffold::bite_scaffold chat2Data::proto
)

add_library(gateway_server STATIC gatewayServer.cc)
add_library(GatewayService::server ALIAS gateway_server)
target_compile_features(gateway_server PUBLIC cxx_std_17)
set_target_properties(gateway_server PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(gateway_server PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gateway_server PUBLIC GatewayService::impl Threads::Threads)

add_executable(gateway_service main.cc)
target_compile_features(gateway_service PRIVATE cxx_std_17)
set_target_properties(gateway_service PROPERTIES
    CXX_EXTENSIONS OFF OUTPUT_NAME gatewayService
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/build"
)
target_link_libraries(gateway_service PRIVATE GatewayService::server)
