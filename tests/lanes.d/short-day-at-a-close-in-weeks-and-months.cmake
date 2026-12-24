if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_short_day_at_a_close_in_weeks_and_months)
    pineforge_add_unit_test(test_short_day_at_a_close_in_weeks_and_months)
endif()
