cmake_minimum_required(VERSION 3.16)

# 默认导出真实编译参数，供 VS Code 等工具同步包含目录、宏和预包含头。
set(CMAKE_EXPORT_COMPILE_COMMANDS ON CACHE BOOL "Export compilation commands for C++ tools")
project(chat2Data LANGUAGES CXX)

# 工作区的 CMakeLists.txt 是符号链接，按真实文件位置寻找旁边已安装的 Release 脚手架。
# PATHS 只补充默认搜索位置，调用方仍可通过 bite_scaffold_DIR 或 CMAKE_PREFIX_PATH 指定安装包。
get_filename_component(CHAT2_DATA_CMAKE_FILE "${CMAKE_CURRENT_LIST_FILE}" REALPATH)
get_filename_component(CHAT2_DATA_SOURCE_DIRECTORY "${CHAT2_DATA_CMAKE_FILE}" DIRECTORY)
find_package(bite_scaffold CONFIG REQUIRED
    PATHS "${CHAT2_DATA_SOURCE_DIRECTORY}/../../cpp-microservice-scaffold/install-release"
)

add_library(chat2_data_common STATIC
    common/errorHandler.cc
    common/utils.cc
)
add_library(chat2Data::common ALIAS chat2_data_common)
target_compile_features(chat2_data_common PUBLIC cxx_std_17)
set_target_properties(chat2_data_common PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(chat2_data_common PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/common>
)

if(NOT TARGET chat_sdk)
    add_subdirectory("${CHAT2_DATA_SOURCE_DIRECTORY}/../cpp-ai-chat-sdk"
        "${CMAKE_CURRENT_BINARY_DIR}/chat-sdk" EXCLUDE_FROM_ALL)
endif()

add_subdirectory(proto)
add_subdirectory(data)
add_subdirectory(svc_gatewayService)
add_subdirectory(svc_userService)
add_subdirectory(svc_notifyService)
add_subdirectory(svc_excelParserService)
add_subdirectory(svc_fileService)
add_subdirectory(svc_dbService)
add_subdirectory(svc_aiService)

include(CTest)
if(BUILD_TESTING)
    find_package(Threads REQUIRED)
    find_package(GTest CONFIG REQUIRED)
    add_subdirectory(test/other/rpcFactory)
    add_executable(chat2_data_error_handler_test
        test/other/errorHandler/errorHandlerTest.cc
    )
    set_target_properties(chat2_data_error_handler_test PROPERTIES
        CXX_EXTENSIONS OFF
        OUTPUT_NAME errorHandlerTest
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/test/other/errorHandler"
    )
    target_link_libraries(chat2_data_error_handler_test PRIVATE
        chat2Data::common GTest::gtest_main
    )
    add_test(NAME chat2_data_error_handler_test COMMAND chat2_data_error_handler_test)
    set_tests_properties(chat2_data_error_handler_test PROPERTIES
        TIMEOUT 10
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/test/other/errorHandler"
    )

    add_executable(chat2_data_uuid_test test/other/uuid/uuidTest.cc)
    set_target_properties(chat2_data_uuid_test PROPERTIES
        CXX_EXTENSIONS OFF
        OUTPUT_NAME uuidTest
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/test/other/uuid"
    )
    target_link_libraries(chat2_data_uuid_test PRIVATE
        chat2Data::common GTest::gtest_main Threads::Threads
    )
    add_test(NAME chat2_data_uuid_test COMMAND chat2_data_uuid_test)
    set_tests_properties(chat2_data_uuid_test PROPERTIES
        TIMEOUT 30
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/test/other/uuid"
    )
    add_executable(chat2_data_gateway_server_test test/svc_gatewayService/gatewayServerTest.cc)
    set_target_properties(chat2_data_gateway_server_test PROPERTIES
        CXX_EXTENSIONS OFF
        OUTPUT_NAME gatewayServerTest
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/test/svc_gatewayService"
    )
    target_link_libraries(chat2_data_gateway_server_test PRIVATE
        GatewayService::server GTest::gtest_main Threads::Threads
    )
    add_test(NAME chat2_data_gateway_server_test COMMAND chat2_data_gateway_server_test)
    set_tests_properties(chat2_data_gateway_server_test PROPERTIES
        TIMEOUT 60
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/test/svc_gatewayService"
    )
    add_subdirectory(test/svc_userService)
    add_subdirectory(test/svc_gatewayService/userService)
    add_subdirectory(test/svc_gatewayService/fileService)
    add_subdirectory(test/svc_gatewayService/dbService)
    add_subdirectory(test/svc_gatewayService/aiService)
    add_subdirectory(test/svc_notifyService)
    add_subdirectory(test/svc_excelParserService)
    add_subdirectory(test/svc_fileService)
    add_subdirectory(test/svc_aiService)
    add_subdirectory(test/svc_dbService)
endif()
