if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1454_calendar_period_last_trading_day)
    pineforge_add_unit_test(test_issue_1454_calendar_period_last_trading_day)
endif()
