if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_day_grid_over_clock_change)
    pineforge_add_unit_test(test_day_grid_over_clock_change)
endif()
