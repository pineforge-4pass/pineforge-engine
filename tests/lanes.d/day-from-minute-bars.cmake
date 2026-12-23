if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_day_from_minute_bars)
    pineforge_add_unit_test(test_day_from_minute_bars)
endif()
