if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1117_weekly_on_daily_missing_last_session)
    pineforge_add_unit_test(test_issue_1117_weekly_on_daily_missing_last_session)
endif()
