add_executable(chat2_data_gateway_ai_test gatewayAIServiceTest.cc)
target_link_libraries(chat2_data_gateway_ai_test PRIVATE
    GatewayService::impl chat2Data::common GTest::gtest_main Threads::Threads)
set_target_properties(chat2_data_gateway_ai_test PROPERTIES
    CXX_EXTENSIONS OFF OUTPUT_NAME gatewayAIServiceTest
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME chat2_data_gateway_ai_test COMMAND chat2_data_gateway_ai_test)
set_tests_properties(chat2_data_gateway_ai_test PROPERTIES TIMEOUT 90
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
