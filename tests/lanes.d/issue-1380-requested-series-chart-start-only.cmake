if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1380_requested_series_chart_start_only)
    pineforge_add_unit_test(test_issue_1380_requested_series_chart_start_only)
endif()
