if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_quiet_bar_edges)
    pineforge_add_unit_test(test_quiet_bar_edges)
    # The work counters are part of the debug library.
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        list(APPEND TEST_SOURCES test_quiet_bar_work)
        pineforge_add_unit_test(test_quiet_bar_work)
    endif()
endif()
