add_library(qtx_engine STATIC
    core/foldcase.cpp
    core/jobs.cpp
    core/utf.cpp
    listing/dirlisting.cpp
    listing/dirview.cpp
    listing/naturalkey.cpp
    index/cachefile.cpp
    index/indexservice.cpp
    index/search.cpp
    index/volumeindex.cpp
    index/walk.cpp
)
if(WIN32)
    target_sources(qtx_engine PRIVATE
        core/os_win.cpp
        listing/dirreader_win.cpp
        listing/dirwatcher_win.cpp)
    target_compile_definitions(qtx_engine PUBLIC
        WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000006)
    target_link_libraries(qtx_engine PUBLIC ole32 user32)
else()
    target_sources(qtx_engine PRIVATE
        core/os_linux.cpp
        listing/dirreader_linux.cpp
        listing/dirwatcher_linux.cpp)
endif()
target_include_directories(qtx_engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(qtx_engine PUBLIC Threads::Threads)
