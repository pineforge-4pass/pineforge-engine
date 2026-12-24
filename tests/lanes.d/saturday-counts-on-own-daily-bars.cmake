if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_saturday_counts_on_own_daily_bars)
    pineforge_add_unit_test(test_saturday_counts_on_own_daily_bars)
endif()
