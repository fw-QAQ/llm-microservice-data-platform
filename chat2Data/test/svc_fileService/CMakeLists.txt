find_package(OpenXLSX CONFIG REQUIRED)

add_library(chat2_data_file_test_support STATIC testSupport.cc)
target_include_directories(chat2_data_file_test_support PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(chat2_data_file_test_support PRIVATE
    FILE_TEST_SQL_DIRECTORY="${CMAKE_CURRENT_SOURCE_DIR}/../../data/sql")
target_link_libraries(chat2_data_file_test_support PUBLIC
    chat2Data::fileServer chat2Data::dbRpc chat2Data::excelRpc OpenXLSX::OpenXLSX GTest::gtest Threads::Threads)

foreach(component IN ITEMS fileData worksheetData fileBusiness rpcImpl rpcServer)
    add_executable(chat2_data_file_${component}_test "${component}/${component}Test.cc")
    target_link_libraries(chat2_data_file_${component}_test PRIVATE
        chat2_data_file_test_support GTest::gtest_main)
    set_target_properties(chat2_data_file_${component}_test PROPERTIES
        CXX_EXTENSIONS OFF OUTPUT_NAME "${component}Test"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/${component}")
    add_test(NAME chat2_data_file_${component}_test COMMAND chat2_data_file_${component}_test)
    set_tests_properties(chat2_data_file_${component}_test PROPERTIES TIMEOUT 90
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/${component}")
endforeach()

# 验证会话写入和文件入口更新之间的提交顺序与缓存失效边界。
target_link_libraries(chat2_data_file_fileBusiness_test PRIVATE chat2Data::aiBusiness)
