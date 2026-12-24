if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_request_across_chart_bars_on_a_moved_opening)
    pineforge_add_unit_test(test_request_across_chart_bars_on_a_moved_opening)
endif()
