cmake_minimum_required(VERSION 3.16)
project(redisFactoryTests LANGUAGES CXX)

find_package(GTest CONFIG REQUIRED)
find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(REDIS_PLUS_PLUS REQUIRED IMPORTED_TARGET redis++)

# 两个测试目标直接编译当前 redis.cc，避免链接到尚未更新的脚手架安装库。
add_executable(redis_factory_test redisFactoryTest.cc ../../source/redis.cc)
add_executable(redis_example_test test.cc ../../source/redis.cc)

foreach(target redis_factory_test redis_example_test)
    target_compile_features(${target} PRIVATE cxx_std_17)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../source")
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_link_libraries(${target} PRIVATE PkgConfig::REDIS_PLUS_PLUS Threads::Threads)
endforeach()

set_target_properties(redis_factory_test PROPERTIES OUTPUT_NAME redisFactoryTest)
set_target_properties(redis_example_test PROPERTIES OUTPUT_NAME test)
target_link_libraries(redis_factory_test PRIVATE GTest::gtest_main)

enable_testing()
add_test(NAME redis_factory_test COMMAND redis_factory_test)
set_tests_properties(redis_factory_test PROPERTIES TIMEOUT 30
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
