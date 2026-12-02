# 会话数据层独立测试目标，输出到当前测试目录。
add_executable(chat2_data_session_data_test sessionDataTest.cc)
target_link_libraries(chat2_data_session_data_test PRIVATE chat2_data_test_support GTest::gtest_main)
set_target_properties(chat2_data_session_data_test PROPERTIES CXX_EXTENSIONS OFF OUTPUT_NAME sessionDataTest
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME chat2_data_session_data_test COMMAND chat2_data_session_data_test)
set_tests_properties(chat2_data_session_data_test PROPERTIES TIMEOUT 60
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
