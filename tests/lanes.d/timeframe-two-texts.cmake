# "1D" and "D", "1W" and "W", "1M" and "M" are one timeframe, for the bars and for the chart.
if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_timeframe_two_texts)
    pineforge_add_unit_test(test_timeframe_two_texts)
endif()
