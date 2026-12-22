if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_week_and_night_dates)
    pineforge_add_unit_test(test_live_week_and_night_dates)
endif()
