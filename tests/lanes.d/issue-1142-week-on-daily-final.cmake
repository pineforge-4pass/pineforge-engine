if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1142_week_on_daily_final)
    pineforge_add_unit_test(test_issue_1142_week_on_daily_final)
endif()
