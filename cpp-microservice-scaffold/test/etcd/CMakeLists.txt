cmake_minimum_required(VERSION 3.16)
project(svcWatcherStopTests LANGUAGES CXX)

find_package(bite_scaffold CONFIG REQUIRED)
find_package(GTest CONFIG REQUIRED)
find_package(Threads REQUIRED)

get_filename_component(SCAFFOLD_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
# 直接编译待测实现并启用 sanitizer；安装库只提供日志、工具及其第三方依赖。
# etcd.cc 已定义全部 Etcd 封装符号，链接器不会再从安装库拉入旧的 etcd.o。
add_executable(svc_watcher_test svcWatcherTest.cc "${SCAFFOLD_ROOT}/source/etcd.cc")
target_compile_features(svc_watcher_test PRIVATE cxx_std_17)
set_target_properties(svc_watcher_test PROPERTIES CXX_EXTENSIONS OFF OUTPUT_NAME svcWatcherTest
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(svc_watcher_test BEFORE PRIVATE "${SCAFFOLD_ROOT}/source")
target_compile_options(svc_watcher_test PRIVATE -Wall -Wextra -Wpedantic -Werror
    -fsanitize=address,undefined -fno-omit-frame-pointer)
# 原实现保留了未使用的实例标识辅助函数，本任务不改动该历史代码。
set_source_files_properties("${SCAFFOLD_ROOT}/source/etcd.cc" PROPERTIES COMPILE_OPTIONS -Wno-unused-function)
target_link_options(svc_watcher_test PRIVATE -fsanitize=address,undefined)
target_link_libraries(svc_watcher_test PRIVATE bite_scaffold::bite_scaffold GTest::gtest_main Threads::Threads)

enable_testing()
add_test(NAME svc_watcher_stop_test COMMAND svc_watcher_test)
set_tests_properties(svc_watcher_stop_test PROPERTIES TIMEOUT 45
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
