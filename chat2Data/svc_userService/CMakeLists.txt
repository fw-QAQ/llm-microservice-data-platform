# bcrypt 使用容器已安装的 libxcrypt，复用脚手架传递的 OpenSSL/日志/数据库依赖。
find_path(CRYPT_INCLUDE_DIR NAMES crypt.h)
find_library(CRYPT_LIBRARY NAMES crypt)
if(NOT CRYPT_INCLUDE_DIR OR NOT CRYPT_LIBRARY)
    message(FATAL_ERROR "libxcrypt development headers and library are required")
endif()

add_library(chat2_data_user_business STATIC sessionManager.cc userBusiness.cc)
add_library(chat2Data::userBusiness ALIAS chat2_data_user_business)
target_compile_features(chat2_data_user_business PUBLIC cxx_std_17)
set_target_properties(chat2_data_user_business PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(chat2_data_user_business PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(chat2_data_user_business PRIVATE "${CRYPT_INCLUDE_DIR}")
target_link_libraries(chat2_data_user_business PUBLIC chat2Data::data PRIVATE "${CRYPT_LIBRARY}")

# RPC 服务只接收外部构造的业务对象；服务进程启动与服务注册由后续模块负责。
add_library(chat2_data_user_rpc STATIC userServiceImpl.cc)
add_library(chat2Data::userRpc ALIAS chat2_data_user_rpc)
add_dependencies(chat2_data_user_rpc chat2_data_proto_codegen)
target_compile_features(chat2_data_user_rpc PUBLIC cxx_std_17)
set_target_properties(chat2_data_user_rpc PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(chat2_data_user_rpc PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(chat2_data_user_rpc PUBLIC chat2Data::userBusiness chat2Data::proto)
