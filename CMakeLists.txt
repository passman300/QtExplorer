cmake_minimum_required(VERSION 3.21)
project(QtExplorer VERSION 2.0.0 LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(QTX_BUILD_TESTS "Build the test suites" ON)
option(QTX_BUILD_BENCH "Build qtx_bench" ON)
set(QTX_SANITIZE "" CACHE STRING "Sanitizers for every target, e.g. address,undefined or thread")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/W4 /permissive- /utf-8)
else()
    add_compile_options(-Wall -Wextra -Wpedantic -Wshadow)
endif()
if(QTX_SANITIZE)
    add_compile_options(-fsanitize=${QTX_SANITIZE} -fno-sanitize-recover=all -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=${QTX_SANITIZE})
endif()

find_package(Threads REQUIRED)

add_subdirectory(engine)

if(QTX_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests/engine)
endif()
if(QTX_BUILD_BENCH)
    add_subdirectory(bench)
endif()
