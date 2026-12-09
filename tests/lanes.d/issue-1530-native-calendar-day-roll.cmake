if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1530_native_calendar_day_roll)
    pineforge_add_unit_test(test_issue_1530_native_calendar_day_roll)
endif()
