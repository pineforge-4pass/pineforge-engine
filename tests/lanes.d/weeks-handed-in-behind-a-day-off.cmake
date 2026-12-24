if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_weeks_handed_in_behind_a_day_off)
    pineforge_add_unit_test(test_weeks_handed_in_behind_a_day_off)
endif()
