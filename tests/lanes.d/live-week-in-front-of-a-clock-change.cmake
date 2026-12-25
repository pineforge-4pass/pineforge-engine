if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_week_in_front_of_a_clock_change)
    pineforge_add_unit_test(test_live_week_in_front_of_a_clock_change)
endif()
