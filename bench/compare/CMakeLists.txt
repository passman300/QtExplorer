# The comparison with other file managers. On its own: it knows nothing of the engine or the
# app, and it runs without any library beside it.
set(compare_core json.cpp frames.cpp results.cpp)
if(WIN32)
    add_executable(qtx_compare main_win.cpp app_win.cpp screen_win.cpp machine_win.cpp ${compare_core} compare.rc)
    target_compile_definitions(qtx_compare PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _WIN32_WINNT=0x0A00
                                                   NTDDI_VERSION=0x0A000006 _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(qtx_compare PRIVATE d3d11 dxgi dwmapi windowscodecs ole32 oleaut32 uuid bcrypt version winmm
                                              powrprof advapi32 shell32 user32 gdi32)
    if(MSVC)
        set_target_properties(qtx_compare PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_link_options(qtx_compare PRIVATE /MANIFEST:NO)
        target_link_libraries(qtx_compare PRIVATE uiautomationcore)
    else()
        target_link_options(qtx_compare PRIVATE -static)
    endif()
    set(compare_files apps.json run-compare.cmd README.md)
    foreach(file ${compare_files})
        configure_file(${file} ${CMAKE_CURRENT_BINARY_DIR}/${file} COPYONLY)
    endforeach()
    install(TARGETS qtx_compare RUNTIME DESTINATION compare)
    install(FILES ${compare_files} DESTINATION compare)
endif()

if(QTX_BUILD_TESTS)
    add_executable(qtx_compare_tests test_compare.cpp ${compare_core})
    target_compile_definitions(qtx_compare_tests PRIVATE _CRT_SECURE_NO_WARNINGS COMPARE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME compare COMMAND qtx_compare_tests)
endif()
