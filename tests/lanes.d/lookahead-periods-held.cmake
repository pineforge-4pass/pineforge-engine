if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_lookahead_periods_held)
    pineforge_add_unit_test(test_lookahead_periods_held)
endif()
