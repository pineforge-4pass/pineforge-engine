if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_weeks_at_their_closes_behind_days_off)
    pineforge_add_unit_test(test_weeks_at_their_closes_behind_days_off)
endif()
