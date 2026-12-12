if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_session_day_edge_flags)
    pineforge_add_unit_test(test_session_day_edge_flags)
endif()
