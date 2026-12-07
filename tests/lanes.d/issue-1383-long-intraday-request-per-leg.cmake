if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1383_long_intraday_request_per_leg)
    pineforge_add_unit_test(test_issue_1383_long_intraday_request_per_leg)
endif()
