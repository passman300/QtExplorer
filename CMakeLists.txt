cmake_minimum_required(VERSION 3.21)
project(QtExplorer VERSION 2.0.0 LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(QTX_BUILD_TESTS "Build the test suites" ON)
option(QTX_BUILD_BENCH "Build qtx_bench" ON)
option(QTX_BUILD_APP "Build the Qt application" ON)
option(QTX_CCACHE "Use ccache when it is installed" ON)
option(QTX_MOLD "Link with mold when it is installed" ON)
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

# Build speed. Objects are shared between git worktrees: paths below this source tree are
# hashed as relative ones, so a fresh worktree starts with a warm cache.
find_program(QTX_CCACHE_PROGRAM ccache)
if(QTX_CCACHE AND QTX_CCACHE_PROGRAM AND NOT MSVC)
    set(CMAKE_CXX_COMPILER_LAUNCHER ${CMAKE_COMMAND} -E env
        CCACHE_BASEDIR=${CMAKE_SOURCE_DIR} CCACHE_NOHASHDIR=1 ${QTX_CCACHE_PROGRAM})
endif()
find_program(QTX_MOLD_PROGRAM mold)
if(QTX_MOLD AND QTX_MOLD_PROGRAM AND UNIX AND NOT APPLE)
    add_link_options(-fuse-ld=mold)
endif()

find_package(Threads REQUIRED)

if(WIN32)
    enable_language(RC)
    function(qtx_use_manifest target) # app.rc holds the manifest, so the linker must not add its own
        target_sources(${target} PRIVATE ${CMAKE_SOURCE_DIR}/app/app.rc)
        if(MSVC)
            target_link_options(${target} PRIVATE /MANIFEST:NO)
        endif()
    endfunction()
endif()

add_subdirectory(engine)
if(WIN32 AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/helper/CMakeLists.txt)
    add_subdirectory(helper)
endif()
if(QTX_BUILD_APP)
    find_package(Qt6 6.4 REQUIRED COMPONENTS Core Gui Widgets Svg)
    add_subdirectory(app)
endif()

if(MSVC) # the runtime goes beside the program, so that nothing has to be installed first
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION bin)
    set(CMAKE_INSTALL_UCRT_LIBRARIES OFF) # part of Windows 10 and later
    include(InstallRequiredSystemLibraries)
endif()

if(QTX_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests/engine)
    if(QTX_BUILD_APP)
        find_package(Qt6 6.4 REQUIRED COMPONENTS Test)
        add_subdirectory(tests/ui)
    endif()
endif()
if(QTX_BUILD_BENCH)
    add_subdirectory(bench)
endif()
