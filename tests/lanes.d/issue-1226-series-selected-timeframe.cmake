if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1226_series_selected_timeframe)
    pineforge_add_unit_test(test_issue_1226_series_selected_timeframe)
endif()
