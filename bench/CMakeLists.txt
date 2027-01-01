add_executable(qtx_bench main.cpp dataset.cpp report.cpp engine_cases.cpp ui_cases.cpp $<$<BOOL:${WIN32}>:floor_win.cpp>)
target_include_directories(qtx_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(qtx_bench PRIVATE qtx_engine)

# The paint and start cases need Qt, so they live in a program of their own.
set(bench_cases list sort scan search apply cache)
if(QTX_BUILD_APP)
    add_executable(qtx_uibench uibench.cpp)
    target_link_libraries(qtx_uibench PRIVATE qtx_app)
    add_dependencies(qtx_bench qtx_uibench)
    list(APPEND bench_cases paint start)
endif()

# Smoke runs with three times the budget, for slow machines. Meaningless without
# optimisation or with a sanitizer.
if(QTX_BUILD_TESTS AND NOT QTX_SANITIZE AND NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    foreach(case ${bench_cases})
        add_test(NAME bench.${case} COMMAND qtx_bench ${case} --scale 3)
        set_tests_properties(bench.${case} PROPERTIES LABELS bench RUN_SERIAL TRUE TIMEOUT 600)
    endforeach()
endif()
add_subdirectory(compare)
