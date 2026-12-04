cmake_minimum_required(VERSION 3.16)

# 允许从 proto 目录独立构建，也支持由项目根目录引入。
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(chat2DataProto LANGUAGES CXX)
endif()

find_package(Protobuf REQUIRED)

# 按任务约定将生成代码写入 proto/protoCode，中间文件保留在构建目录。
set(PROTO_CODE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/protoCode")
file(GLOB PROTO_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.proto")
set(PROTO_SOURCES)
set(PROTO_HEADERS)
foreach(protoFile IN LISTS PROTO_FILES)
    get_filename_component(protoName "${protoFile}" NAME_WE)
    set(protoSource "${PROTO_CODE_DIRECTORY}/${protoName}.pb.cc")
    set(protoHeader "${PROTO_CODE_DIRECTORY}/${protoName}.pb.h")
    add_custom_command(
        OUTPUT "${protoSource}" "${protoHeader}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${PROTO_CODE_DIRECTORY}"
        COMMAND protobuf::protoc
            "--proto_path=${CMAKE_CURRENT_SOURCE_DIR}"
            "--cpp_out=${PROTO_CODE_DIRECTORY}"
            "${protoFile}"
        # 任一协议变化时重新生成，以覆盖同目录协议之间的 import 依赖。
        DEPENDS ${PROTO_FILES} protobuf::protoc
        COMMENT "Generating C++ protocol for ${protoName}"
        VERBATIM
    )
    list(APPEND PROTO_SOURCES "${protoSource}")
    list(APPEND PROTO_HEADERS "${protoHeader}")
endforeach()

add_custom_target(chat2_data_proto_codegen DEPENDS ${PROTO_SOURCES} ${PROTO_HEADERS})
add_library(chat2_data_proto STATIC ${PROTO_SOURCES} ${PROTO_HEADERS})
add_library(chat2Data::proto ALIAS chat2_data_proto)
add_dependencies(chat2_data_proto chat2_data_proto_codegen)
target_compile_features(chat2_data_proto PUBLIC cxx_std_17)
set_target_properties(chat2_data_proto PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(chat2_data_proto PUBLIC "${PROTO_CODE_DIRECTORY}")
target_link_libraries(chat2_data_proto PUBLIC protobuf::libprotobuf)
