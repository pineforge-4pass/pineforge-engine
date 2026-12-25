if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_late_listed_day_round_the_clock)
    pineforge_add_unit_test(test_late_listed_day_round_the_clock)
endif()
