cmake_minimum_required(VERSION 3.16)
project(chat2ExcelEasy LANGUAGES CXX)

find_package(OpenXLSX CONFIG REQUIRED)
find_package(bite_scaffold CONFIG REQUIRED)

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

include(CTest)
if(BUILD_TESTING)
    find_package(GTest CONFIG REQUIRED)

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
