cmake_minimum_required(VERSION 3.16)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR AND NOT TARGET chat2Data::common)
    project(chat2DataNotifyService LANGUAGES CXX)
    option(BUILD_TESTING "Build chat2Data tests" OFF)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}/chat2Data")
    return()
endif()

find_package(bite_scaffold CONFIG REQUIRED)
find_package(CURL REQUIRED)
find_package(Threads REQUIRED)

add_library(chat2_data_notify_business STATIC
    emailSender.cc verifyCodeEmailSender.cc normalEmailSender.cc emailWorker.cc notifyBusiness.cc)
add_library(chat2Data::notifyBusiness ALIAS chat2_data_notify_business)
target_compile_features(chat2_data_notify_business PUBLIC cxx_std_17)
set_target_properties(chat2_data_notify_business PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(chat2_data_notify_business PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(chat2_data_notify_business PUBLIC
    chat2Data::common bite_scaffold::bite_scaffold CURL::libcurl Threads::Threads)

add_library(chat2_data_notify_rpc STATIC notifyServiceImpl.cc)
add_library(chat2Data::notifyRpc ALIAS chat2_data_notify_rpc)
add_dependencies(chat2_data_notify_rpc chat2_data_proto_codegen)
target_compile_features(chat2_data_notify_rpc PUBLIC cxx_std_17)
set_target_properties(chat2_data_notify_rpc PROPERTIES CXX_EXTENSIONS OFF)
target_link_libraries(chat2_data_notify_rpc PUBLIC chat2Data::notifyBusiness chat2Data::proto)

add_library(chat2_data_notify_server STATIC notifyServer.cc)
add_library(chat2Data::notifyServer ALIAS chat2_data_notify_server)
target_compile_features(chat2_data_notify_server PUBLIC cxx_std_17)
set_target_properties(chat2_data_notify_server PROPERTIES CXX_EXTENSIONS OFF)
target_link_libraries(chat2_data_notify_server PUBLIC chat2Data::notifyRpc)

add_executable(notify_service main.cc)
target_compile_features(notify_service PRIVATE cxx_std_17)
set_target_properties(notify_service PROPERTIES CXX_EXTENSIONS OFF OUTPUT_NAME notifyService)
target_link_libraries(notify_service PRIVATE chat2Data::notifyServer)
