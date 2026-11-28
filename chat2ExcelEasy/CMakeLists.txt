cmake_minimum_required(VERSION 3.16)
project(chat2ExcelEasy LANGUAGES CXX)

find_package(OpenXLSX CONFIG REQUIRED)
find_package(bite_scaffold CONFIG REQUIRED)
set(GFLAGS_USE_TARGET_NAMESPACE TRUE)
find_package(gflags CONFIG REQUIRED)

find_package(Threads REQUIRED)
# 复用同一仓库的 ChatSDK 源码；独立构建目录，不替换系统已安装的 SDK。
get_filename_component(CHAT2EXCEL_SOURCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}" REALPATH)
set(CHAT_SDK_SOURCE_DIR "${CHAT2EXCEL_SOURCE_ROOT}/../cpp-ai-chat-sdk" CACHE PATH
    "ChatSDK source directory with deepseek-chat support")
if(NOT TARGET chat_sdk)
    add_subdirectory("${CHAT_SDK_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/chat-sdk" EXCLUDE_FROM_ALL)
endif()
find_package(httplib CONFIG QUIET)
if(NOT TARGET httplib::httplib)
    find_path(CPP_HTTPLIB_INCLUDE_DIR NAMES httplib.h)
    if(NOT CPP_HTTPLIB_INCLUDE_DIR)
        message(FATAL_ERROR "cpp-httplib headers were not found; set CPP_HTTPLIB_INCLUDE_DIR")
    endif()
    add_library(cpp_httplib INTERFACE)
    target_include_directories(cpp_httplib SYSTEM INTERFACE ${CPP_HTTPLIB_INCLUDE_DIR})
    target_link_libraries(cpp_httplib INTERFACE Threads::Threads)
    add_library(httplib::httplib ALIAS cpp_httplib)
endif()

add_library(chat2_excel_server source/chat2ExcelServer.cc)
# build/www 是运行时目录；web 保留可纳入版本管理的源文件（仓库忽略 build）。
set(CHAT2EXCEL_WEB_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/build/www")
file(GLOB_RECURSE CHAT2EXCEL_WEB_FILES CONFIGURE_DEPENDS LIST_DIRECTORIES false
    RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/web" "${CMAKE_CURRENT_SOURCE_DIR}/web/*")
foreach(webFile IN LISTS CHAT2EXCEL_WEB_FILES)
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/web/${webFile}"
        "${CHAT2EXCEL_WEB_DIRECTORY}/${webFile}" COPYONLY)
endforeach()
target_compile_features(chat2_excel_server PUBLIC cxx_std_17)
# ChatSDK 和本项目中的 httplib 定义保持一致，避免 HTTPS 宏不同造成 ODR 冲突。
target_compile_definitions(chat2_excel_server PUBLIC CPPHTTPLIB_OPENSSL_SUPPORT)
set_target_properties(chat2_excel_server PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(chat2_excel_server PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/source)
target_compile_definitions(chat2_excel_server PRIVATE
    CHAT2EXCEL_UPLOAD_DIRECTORY="${CMAKE_CURRENT_SOURCE_DIR}/source/excelFile"
    CHAT2EXCEL_WEB_DIRECTORY="${CHAT2EXCEL_WEB_DIRECTORY}"
)
target_link_libraries(chat2_excel_server
    PRIVATE httplib::httplib bite_scaffold::bite_scaffold Threads::Threads chat_sdk
)

add_executable(chat2ExcelEasy source/main.cc)
target_compile_features(chat2ExcelEasy PRIVATE cxx_std_17)
set_target_properties(chat2ExcelEasy PROPERTIES CXX_EXTENSIONS OFF)
target_link_libraries(chat2ExcelEasy PRIVATE
    chat2_excel_server bite_scaffold::bite_scaffold gflags::gflags
)

add_library(excel_parser source/execlParser.cpp)
target_compile_features(excel_parser PUBLIC cxx_std_17)
set_target_properties(excel_parser PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(excel_parser PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/source>
)
target_link_libraries(excel_parser
    PUBLIC OpenXLSX::OpenXLSX
    PRIVATE bite_scaffold::bite_scaffold
)

# HTTP 服务通过已上传文件 ID 复用 Excel 解析库。
target_link_libraries(chat2_excel_server PRIVATE excel_parser)

include(CTest)
if(BUILD_TESTING)
    find_package(GTest CONFIG REQUIRED)

    add_executable(chat2_excel_server_test
        test/chat2ExcelServerTest/testMain.cc
        test/chat2ExcelServerTest/chat2ExcelServerTest.cpp
        test/chat2ExcelServerTest/uploadFileTest.cpp
        test/chat2ExcelServerTest/promptTemplateTest.cpp
        test/chat2ExcelServerTest/sendMessageTest.cpp
    )
    target_link_libraries(chat2_excel_server_test PRIVATE
        chat2_excel_server httplib::httplib GTest::gtest
        gflags::gflags bite_scaffold::bite_scaffold OpenXLSX::OpenXLSX
    )
    add_test(NAME chat2_excel_server_test COMMAND chat2_excel_server_test)
    set_tests_properties(chat2_excel_server_test PROPERTIES TIMEOUT 30)

    add_executable(excel_parser_test
        test/excelParserTest/excelParserTest.cpp
    )
    target_compile_definitions(excel_parser_test PRIVATE
        EXCEL_PARSER_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/excelParserTest"
    )
    target_link_libraries(excel_parser_test PRIVATE
        excel_parser GTest::gtest_main
    )
    add_test(NAME excel_parser_test COMMAND excel_parser_test)

    # 单独的数据生成目标，创建样例文件时不启动测试。
    add_executable(excel_parser_test_data
        test/excelParserTest/generateTestData.cpp
    )
    target_compile_features(excel_parser_test_data PRIVATE cxx_std_17)
    target_link_libraries(excel_parser_test_data PRIVATE OpenXLSX::OpenXLSX)
endif()
