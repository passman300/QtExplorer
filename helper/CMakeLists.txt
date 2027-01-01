# The elevated helper. It compiles the few engine files that it needs by itself instead of
# linking qtx_engine: less code runs as administrator, and with MSVC the library uses the
# DLL runtime while this program must be static.
enable_language(RC)
set(engine ${CMAKE_SOURCE_DIR}/engine)
add_executable(qtx_idxhelper WIN32 main.cpp helper.rc
    ${engine}/core/foldcase.cpp ${engine}/core/os_win.cpp ${engine}/core/utf.cpp
    ${engine}/ipc/helpersession.cpp ${engine}/ipc/pipe_win.cpp ${engine}/ipc/protocol.cpp
    ${engine}/ntfs/mftrecord.cpp ${engine}/ntfs/mftscan.cpp ${engine}/ntfs/volume_win.cpp)
target_include_directories(qtx_idxhelper PRIVATE ${engine})
target_compile_definitions(qtx_idxhelper PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000006)
target_link_libraries(qtx_idxhelper PRIVATE advapi32 shell32 user32 Threads::Threads)
set_target_properties(qtx_idxhelper PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
if(MSVC)
    target_compile_definitions(qtx_idxhelper PRIVATE _CRT_SECURE_NO_WARNINGS)
    # The manifest comes from helper.rc. Even the imports come from System32 only.
    target_link_options(qtx_idxhelper PRIVATE /MANIFEST:NO /DEPENDENTLOADFLAG:0x800 /GUARD:CF)
    target_compile_options(qtx_idxhelper PRIVATE /guard:cf)
else()
    target_link_options(qtx_idxhelper PRIVATE -static)
endif()
# The app looks for it beside itself, also when it runs from the build directory.
set_target_properties(qtx_idxhelper PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/app)
install(TARGETS qtx_idxhelper RUNTIME DESTINATION bin)
