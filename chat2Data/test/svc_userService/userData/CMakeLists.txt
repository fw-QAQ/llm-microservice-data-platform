# 测试程序直接输出到当前测试源码目录，中间文件仍在总构建目录。
add_executable(chat2_data_user_data_test userDataTest.cc)
target_link_libraries(chat2_data_user_data_test PRIVATE chat2_data_test_support GTest::gtest_main)
set_target_properties(chat2_data_user_data_test PROPERTIES CXX_EXTENSIONS OFF OUTPUT_NAME userDataTest
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME chat2_data_user_data_test COMMAND chat2_data_user_data_test)
set_tests_properties(chat2_data_user_data_test PROPERTIES TIMEOUT 60
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
