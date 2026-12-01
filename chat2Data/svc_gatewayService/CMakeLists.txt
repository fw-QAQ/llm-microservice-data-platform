cmake_minimum_required(VERSION 3.10)
project(GatewayService LANGUAGES CXX)

find_package(bite_scaffold CONFIG REQUIRED)
find_package(Threads REQUIRED)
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
target_link_libraries(gateway_service_impl PUBLIC
    httplib::httplib bite_scaffold::bite_scaffold
)

add_library(gateway_server STATIC gatewayServer.cc)
add_library(GatewayService::server ALIAS gateway_server)
target_compile_features(gateway_server PUBLIC cxx_std_17)
set_target_properties(gateway_server PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(gateway_server PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gateway_server PUBLIC GatewayService::impl Threads::Threads)

add_executable(gateway_service main.cc)
target_compile_features(gateway_service PRIVATE cxx_std_17)
set_target_properties(gateway_service PROPERTIES CXX_EXTENSIONS OFF OUTPUT_NAME gatewayService)
target_link_libraries(gateway_service PRIVATE GatewayService::server)
