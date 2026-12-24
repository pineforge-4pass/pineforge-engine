if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_chart_bars_begin_with_their_first_day)
    pineforge_add_unit_test(test_chart_bars_begin_with_their_first_day)
endif()
