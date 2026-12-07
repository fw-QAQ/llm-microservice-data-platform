add_executable(chat2_data_rpc_factory_test rpcFactoryTest.cc)
add_dependencies(chat2_data_rpc_factory_test chat2_data_proto_codegen)
target_link_libraries(chat2_data_rpc_factory_test PRIVATE
    chat2Data::proto bite_scaffold::bite_scaffold GTest::gtest_main Threads::Threads)
set_target_properties(chat2_data_rpc_factory_test PROPERTIES
    CXX_EXTENSIONS OFF OUTPUT_NAME rpcFactoryTest
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME chat2_data_rpc_factory_test COMMAND chat2_data_rpc_factory_test)
set_tests_properties(chat2_data_rpc_factory_test PROPERTIES
    TIMEOUT 30 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
