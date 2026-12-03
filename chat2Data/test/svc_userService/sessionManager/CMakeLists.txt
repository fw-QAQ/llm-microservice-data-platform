add_executable(chat2_data_session_manager_test sessionManagerTest.cc)
target_link_libraries(chat2_data_session_manager_test PRIVATE
    chat2Data::userBusiness chat2_data_test_support GTest::gtest_main)
set_target_properties(chat2_data_session_manager_test PROPERTIES
    CXX_EXTENSIONS OFF OUTPUT_NAME sessionManagerTest
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME chat2_data_session_manager_test COMMAND chat2_data_session_manager_test)
set_tests_properties(chat2_data_session_manager_test PROPERTIES TIMEOUT 60
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
