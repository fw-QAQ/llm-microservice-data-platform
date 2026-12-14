add_library(chat2_data_db_test_support STATIC testSupport.cc)
target_link_libraries(chat2_data_db_test_support PUBLIC chat2Data::dbDriver GTest::gtest Threads::Threads)
target_include_directories(chat2_data_db_test_support PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

foreach(component IN ITEMS databaseSchema sqlValidator sqliteDatabase mysqlDatabase databaseFactory)
    add_executable(chat2_data_db_${component}_test "${component}/${component}Test.cc")
    target_link_libraries(chat2_data_db_${component}_test PRIVATE chat2_data_db_test_support)
    set_target_properties(chat2_data_db_${component}_test PROPERTIES
        CXX_EXTENSIONS OFF OUTPUT_NAME "${component}Test"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/${component}")
    add_test(NAME chat2_data_db_${component}_test COMMAND chat2_data_db_${component}_test)
    set_tests_properties(chat2_data_db_${component}_test PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/${component}")
endforeach()

foreach(component IN ITEMS dbBusiness rpcImpl mysqlBusiness rpcServer)
    add_executable(chat2_data_db_${component}_test "${component}/${component}Test.cc")
    target_link_libraries(chat2_data_db_${component}_test PRIVATE chat2_data_db_test_support chat2Data::dbServer)
    set_target_properties(chat2_data_db_${component}_test PROPERTIES
        CXX_EXTENSIONS OFF OUTPUT_NAME "${component}Test"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/${component}")
    add_test(NAME chat2_data_db_${component}_test COMMAND chat2_data_db_${component}_test)
    set_tests_properties(chat2_data_db_${component}_test PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
endforeach()
