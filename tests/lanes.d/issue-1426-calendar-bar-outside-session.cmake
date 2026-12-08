if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1426_calendar_bar_outside_session)
    pineforge_add_unit_test(test_issue_1426_calendar_bar_outside_session)
endif()
