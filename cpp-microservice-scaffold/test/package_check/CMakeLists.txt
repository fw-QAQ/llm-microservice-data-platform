cmake_minimum_required(VERSION 3.16)

project(package_check LANGUAGES CXX)

find_package(bite_scaffold REQUIRED)

add_executable(package_check main.cc)

target_link_libraries(package_check PRIVATE
    bite_scaffold::bite_scaffold
)