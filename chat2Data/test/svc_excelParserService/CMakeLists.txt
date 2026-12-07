add_library(chat2_data_excel_test_support STATIC testSupport.cc)
target_link_libraries(chat2_data_excel_test_support PUBLIC chat2Data::excelServer GTest::gtest Threads::Threads)
target_include_directories(chat2_data_excel_test_support PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

foreach(component IN ITEMS excelParser excelParserBusiness rpcImpl rpcServer)
    add_executable(chat2_data_excel_${component}_test "${component}/${component}Test.cc")
    target_link_libraries(chat2_data_excel_${component}_test PRIVATE
        chat2_data_excel_test_support GTest::gtest_main)
    set_target_properties(chat2_data_excel_${component}_test PROPERTIES
        CXX_EXTENSIONS OFF OUTPUT_NAME "${component}Test"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/${component}")
    add_test(NAME chat2_data_excel_${component}_test COMMAND chat2_data_excel_${component}_test)
    set_tests_properties(chat2_data_excel_${component}_test PROPERTIES TIMEOUT 60
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/${component}")
endforeach()
