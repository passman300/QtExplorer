# test_<suite>.cpp holds one suite and is picked up by name.
file(GLOB test_sources CONFIGURE_DEPENDS test_*.cpp)
if(NOT WIN32)
    list(FILTER test_sources EXCLUDE REGEX "_win\\.cpp$")
endif()
add_executable(qtx_engine_tests main.cpp ${test_sources})
target_include_directories(qtx_engine_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(qtx_engine_tests PRIVATE qtx_engine)

foreach(source ${test_sources})
    get_filename_component(suite ${source} NAME_WE)
    string(REPLACE "test_" "" suite ${suite})
    add_test(NAME engine.${suite} COMMAND qtx_engine_tests ${suite})
    set_tests_properties(engine.${suite} PROPERTIES TIMEOUT 300)
    if(suite STREQUAL "real_win") # CI runs it with its output, which has measurements
        set_tests_properties(engine.${suite} PROPERTIES LABELS real RUN_SERIAL TRUE)
    endif()
endforeach()
