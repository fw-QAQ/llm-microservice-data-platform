cmake_minimum_required(VERSION 3.16)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR AND NOT TARGET chat2Data::common)
    project(chat2DataDatabaseService LANGUAGES CXX)
    option(BUILD_TESTING "Build chat2Data tests" OFF)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}/chat2Data")
    return()
endif()

add_subdirectory(dbDriver)
