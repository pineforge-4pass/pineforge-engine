if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_night_before_an_unlisted_day_off)
    pineforge_add_unit_test(test_night_before_an_unlisted_day_off)
endif()
