if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_weeks_made_of_daily_openings)
    pineforge_add_unit_test(test_weeks_made_of_daily_openings)
endif()
