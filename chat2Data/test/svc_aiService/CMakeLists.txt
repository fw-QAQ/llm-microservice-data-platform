# 复用文件服务的隔离测试库及清理流程，文件和聊天会话需要使用同一组外键。
add_executable(chat2_data_ai_rpc_test rpcImpl/aiServiceImplTest.cc)
target_link_libraries(chat2_data_ai_rpc_test PRIVATE
    chat2Data::aiServer chat2_data_file_test_support GTest::gtest_main)
set_target_properties(chat2_data_ai_rpc_test PROPERTIES
    CXX_EXTENSIONS OFF OUTPUT_NAME aiServiceImplTest
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/rpcImpl")
add_test(NAME chat2_data_ai_rpc_test COMMAND chat2_data_ai_rpc_test)
set_tests_properties(chat2_data_ai_rpc_test PROPERTIES TIMEOUT 90
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/rpcImpl")

# 与 ChatSDK 一致地启用 httplib 的 TLS 支持，回环测试本身只使用 HTTP。
target_sources(chat2_data_ai_rpc_test PRIVATE message/messageTest.cc)
target_compile_definitions(chat2_data_ai_rpc_test PRIVATE CPPHTTPLIB_OPENSSL_SUPPORT)
target_link_libraries(chat2_data_ai_rpc_test PRIVATE httplib::httplib)
