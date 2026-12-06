foreach(component IN ITEMS emailSender emailWorker notifyBusiness rpcImpl rpcServer)
    add_executable(chat2_data_notify_${component}_test "${component}/${component}Test.cc")
    target_link_libraries(chat2_data_notify_${component}_test PRIVATE
        chat2Data::notifyServer GTest::gtest_main Threads::Threads)
    target_include_directories(chat2_data_notify_${component}_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    set_target_properties(chat2_data_notify_${component}_test PROPERTIES
        CXX_EXTENSIONS OFF OUTPUT_NAME "${component}Test"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/${component}")
    add_test(NAME chat2_data_notify_${component}_test COMMAND chat2_data_notify_${component}_test)
    set_tests_properties(chat2_data_notify_${component}_test PROPERTIES TIMEOUT 90
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/${component}")
endforeach()
