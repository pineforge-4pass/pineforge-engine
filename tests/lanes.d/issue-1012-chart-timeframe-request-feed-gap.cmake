if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1012_chart_timeframe_request_feed_gap)
    pineforge_add_unit_test(test_issue_1012_chart_timeframe_request_feed_gap)
endif()
