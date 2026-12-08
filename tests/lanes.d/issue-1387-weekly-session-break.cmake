if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1387_weekly_request_session_break_roll)
    pineforge_add_unit_test(test_issue_1387_weekly_request_session_break_roll)
endif()
