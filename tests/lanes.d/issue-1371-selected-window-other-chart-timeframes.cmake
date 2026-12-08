if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1371_selected_window_other_chart_timeframes)
    pineforge_add_unit_test(test_issue_1371_selected_window_other_chart_timeframes)
endif()
