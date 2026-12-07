cmake_minimum_required(VERSION 3.16)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR AND NOT TARGET chat2Data::common)
    project(chat2DataExcelParserService LANGUAGES CXX)
    option(BUILD_TESTING "Build chat2Data tests" OFF)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}/chat2Data")
    return()
endif()

find_package(OpenXLSX CONFIG REQUIRED)
find_package(bite_scaffold CONFIG REQUIRED)

# 复用 OpenXLSX 已链接的 miniz，只补齐其公开 ZIP 校验接口的头文件。
# 优先查找标准安装位置；当前工作区的 OpenXLSX 构建目录保存了相同版本的源头文件及导出头。
set(EXCEL_DEPENDENCY_DIRECTORY "${CHAT2_DATA_SOURCE_DIRECTORY}/../../chat2DataProj/libSource")
find_path(MINIZ_INCLUDE_DIRECTORY NAMES miniz_zip.h PATH_SUFFIXES miniz
    PATHS "${EXCEL_DEPENDENCY_DIRECTORY}/miniz")
find_path(MINIZ_EXPORT_INCLUDE_DIRECTORY NAMES miniz_export.h PATH_SUFFIXES miniz
    PATHS "${MINIZ_INCLUDE_DIRECTORY}" "${EXCEL_DEPENDENCY_DIRECTORY}/OpenXLSX/build/_deps/miniz_fetch-build")
if(NOT MINIZ_INCLUDE_DIRECTORY OR NOT MINIZ_EXPORT_INCLUDE_DIRECTORY)
    message(FATAL_ERROR "Set MINIZ_INCLUDE_DIRECTORY and MINIZ_EXPORT_INCLUDE_DIRECTORY for OpenXLSX's miniz headers")
endif()

add_library(chat2_data_excel_parser STATIC excelParser.cc)
add_library(chat2Data::excelParser ALIAS chat2_data_excel_parser)
target_compile_features(chat2_data_excel_parser PUBLIC cxx_std_17)
set_target_properties(chat2_data_excel_parser PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(chat2_data_excel_parser PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(chat2_data_excel_parser SYSTEM PRIVATE
    "${MINIZ_INCLUDE_DIRECTORY}" "${MINIZ_EXPORT_INCLUDE_DIRECTORY}")
target_compile_definitions(chat2_data_excel_parser PRIVATE MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
target_link_libraries(chat2_data_excel_parser PUBLIC
    chat2Data::common OpenXLSX::OpenXLSX bite_scaffold::bite_scaffold)
target_link_libraries(chat2_data_excel_parser PRIVATE OpenXLSX::miniz)

add_library(chat2_data_excel_business STATIC excelParserBusiness.cc temporaryExcelFile.cc)
add_library(chat2Data::excelBusiness ALIAS chat2_data_excel_business)
add_dependencies(chat2_data_excel_business chat2_data_proto_codegen)
target_link_libraries(chat2_data_excel_business PUBLIC chat2Data::excelParser chat2Data::proto)

add_library(chat2_data_excel_rpc STATIC excelParserServiceImpl.cc)
add_library(chat2Data::excelRpc ALIAS chat2_data_excel_rpc)
target_link_libraries(chat2_data_excel_rpc PUBLIC chat2Data::excelBusiness)

add_library(chat2_data_excel_server STATIC excelParserServer.cc)
add_library(chat2Data::excelServer ALIAS chat2_data_excel_server)
target_link_libraries(chat2_data_excel_server PUBLIC chat2Data::excelRpc)

add_executable(excel_parser_service main.cc)
set_target_properties(excel_parser_service PROPERTIES OUTPUT_NAME excelParserService)
target_link_libraries(excel_parser_service PRIVATE chat2Data::excelServer)

foreach(target IN ITEMS chat2_data_excel_business chat2_data_excel_rpc chat2_data_excel_server excel_parser_service)
    target_compile_features(${target} PUBLIC cxx_std_17)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
endforeach()
