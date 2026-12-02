# 验证码仅使用 Redis，仍复用统一的测试连接配置和定向清理。
add_executable(chat2_data_verify_code_data_test verifyCodeDataTest.cc)
target_link_libraries(chat2_data_verify_code_data_test PRIVATE chat2_data_test_support GTest::gtest_main)
set_target_properties(chat2_data_verify_code_data_test PROPERTIES CXX_EXTENSIONS OFF OUTPUT_NAME verifyCodeDataTest
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME chat2_data_verify_code_data_test COMMAND chat2_data_verify_code_data_test)
set_tests_properties(chat2_data_verify_code_data_test PROPERTIES TIMEOUT 60
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
