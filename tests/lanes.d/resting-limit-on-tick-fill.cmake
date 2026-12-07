if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_resting_limit_on_tick_fill)
    pineforge_add_unit_test(test_resting_limit_on_tick_fill)
endif()
