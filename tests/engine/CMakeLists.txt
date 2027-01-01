add_executable(qtx_engine_tests
    main.cpp
    test_core.cpp
    test_listing.cpp
    test_view.cpp
    test_index.cpp
    test_cache.cpp
    test_search.cpp
    test_service.cpp
)
target_include_directories(qtx_engine_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(qtx_engine_tests PRIVATE qtx_engine)

foreach(suite core listing view index cache search service)
    add_test(NAME engine.${suite} COMMAND qtx_engine_tests ${suite})
    set_tests_properties(engine.${suite} PROPERTIES TIMEOUT 300)
endforeach()
