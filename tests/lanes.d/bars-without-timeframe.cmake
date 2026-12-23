# A run without a stated timeframe takes the distance between its bars, or asks for one.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_bars_without_timeframe)
    pineforge_add_unit_test(test_bars_without_timeframe)
endif()
