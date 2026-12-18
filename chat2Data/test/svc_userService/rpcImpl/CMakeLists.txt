add_executable(chat2_data_user_rpc_test userServiceImplTest.cc)
add_dependencies(chat2_data_user_rpc_test chat2_data_proto_codegen)
target_link_libraries(chat2_data_user_rpc_test PRIVATE
    chat2Data::userRpc chat2_data_test_support chat2_data_user_notify_test_support GTest::gtest_main)
set_target_properties(chat2_data_user_rpc_test PROPERTIES
    CXX_EXTENSIONS OFF OUTPUT_NAME userServiceImplTest
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME chat2_data_user_rpc_test COMMAND chat2_data_user_rpc_test)
set_tests_properties(chat2_data_user_rpc_test PROPERTIES TIMEOUT 60
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
