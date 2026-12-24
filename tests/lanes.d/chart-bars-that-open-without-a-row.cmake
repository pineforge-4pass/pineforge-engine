if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_chart_bars_that_open_without_a_row)
    pineforge_add_unit_test(test_chart_bars_that_open_without_a_row)
endif()
