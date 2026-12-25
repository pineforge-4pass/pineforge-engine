if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_saturday_among_own_daily_bars)
    pineforge_add_unit_test(test_saturday_among_own_daily_bars)
endif()
