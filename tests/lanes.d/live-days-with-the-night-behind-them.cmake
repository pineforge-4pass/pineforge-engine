if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_days_with_the_night_behind_them)
    pineforge_add_unit_test(test_live_days_with_the_night_behind_them)
endif()
