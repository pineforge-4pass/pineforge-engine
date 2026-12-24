if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_minutes_on_a_day_without_early_bars)
    pineforge_add_unit_test(test_minutes_on_a_day_without_early_bars)
endif()
