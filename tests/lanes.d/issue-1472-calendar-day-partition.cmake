if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1472_calendar_day_partition)
    pineforge_add_unit_test(test_issue_1472_calendar_day_partition)
endif()
