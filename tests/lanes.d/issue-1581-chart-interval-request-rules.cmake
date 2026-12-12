if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1581_chart_interval_request_rules)
    pineforge_add_unit_test(test_issue_1581_chart_interval_request_rules)
endif()
