if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_night_ahead_of_a_day_off_opens_a_week)
    pineforge_add_unit_test(test_night_ahead_of_a_day_off_opens_a_week)
endif()
