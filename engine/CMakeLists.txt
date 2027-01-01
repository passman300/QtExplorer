# Every module directory is globbed, so parallel branches never touch this file.
# *_win.cpp and *_linux.cpp are built only on that platform.
file(GLOB_RECURSE engine_sources CONFIGURE_DEPENDS *.cpp *.h)
if(WIN32)
    list(FILTER engine_sources EXCLUDE REGEX "_linux\\.cpp$")
else()
    list(FILTER engine_sources EXCLUDE REGEX "_win\\.cpp$")
endif()
add_library(qtx_engine STATIC ${engine_sources})
if(WIN32)
    target_compile_definitions(qtx_engine PUBLIC
        WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000006)
    if(MSVC)
        target_compile_definitions(qtx_engine PUBLIC _CRT_SECURE_NO_WARNINGS)
    endif()
    target_link_libraries(qtx_engine PUBLIC ole32 oleaut32 uuid shell32 shlwapi advapi32 user32)
endif()
target_include_directories(qtx_engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(qtx_engine PUBLIC Threads::Threads)
