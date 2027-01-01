add_executable(qtx_bench main.cpp dataset.cpp report.cpp engine_cases.cpp)
target_include_directories(qtx_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(qtx_bench PRIVATE qtx_engine)

# Smoke runs with three times the budget, for slow machines. Meaningless without
# optimisation or with a sanitizer.
if(QTX_BUILD_TESTS AND NOT QTX_SANITIZE AND NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    foreach(case list sort scan search apply cache)
        add_test(NAME bench.${case} COMMAND qtx_bench ${case} --scale 3)
        set_tests_properties(bench.${case} PROPERTIES LABELS bench RUN_SERIAL TRUE TIMEOUT 600)
    endforeach()
endif()
