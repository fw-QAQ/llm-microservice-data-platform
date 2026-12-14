cmake_minimum_required(VERSION 3.16)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR AND NOT TARGET chat2Data::common)
    project(chat2DataFileService LANGUAGES CXX)
    option(BUILD_TESTING "Build chat2Data tests" OFF)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}/chat2Data")
    return()
endif()

find_package(bite_scaffold CONFIG REQUIRED)
find_package(Threads REQUIRED)

add_library(chat2_data_file_business STATIC fileBusiness.cc)
add_library(chat2Data::fileBusiness ALIAS chat2_data_file_business)
target_include_directories(chat2_data_file_business PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(chat2_data_file_business PUBLIC chat2Data::data chat2Data::proto Threads::Threads)
add_dependencies(chat2_data_file_business chat2_data_proto_codegen)

add_library(chat2_data_file_rpc STATIC fileServiceImpl.cc)
add_library(chat2Data::fileRpc ALIAS chat2_data_file_rpc)
target_link_libraries(chat2_data_file_rpc PUBLIC chat2Data::fileBusiness)

add_library(chat2_data_file_server STATIC fileServer.cc fileServerBuilder.cc)
add_library(chat2Data::fileServer ALIAS chat2_data_file_server)
target_link_libraries(chat2_data_file_server PUBLIC chat2Data::fileRpc Threads::Threads)

# 正式可执行目标只使用本子服务的 main.cc，测试不代替服务程序。
add_executable(file_service main.cc)
set_target_properties(file_service PROPERTIES OUTPUT_NAME fileService)
target_link_libraries(file_service PRIVATE chat2Data::fileServer)

foreach(target IN ITEMS chat2_data_file_business chat2_data_file_rpc chat2_data_file_server file_service)
    target_compile_features(${target} PUBLIC cxx_std_17)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
endforeach()
