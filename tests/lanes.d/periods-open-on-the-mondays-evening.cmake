if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_periods_open_on_the_mondays_evening)
    pineforge_add_unit_test(test_periods_open_on_the_mondays_evening)
endif()
