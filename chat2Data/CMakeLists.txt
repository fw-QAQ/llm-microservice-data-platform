cmake_minimum_required(VERSION 3.16)
project(chat2Data LANGUAGES CXX)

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

add_subdirectory(proto)
add_subdirectory(data)
add_subdirectory(svc_gatewayService)
add_subdirectory(svc_userService)

include(CTest)
if(BUILD_TESTING)
    find_package(Threads REQUIRED)
    find_package(GTest CONFIG REQUIRED)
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
endif()
