if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1384_time_tradingday_utc_midnight)
    pineforge_add_unit_test(test_issue_1384_time_tradingday_utc_midnight)
endif()
