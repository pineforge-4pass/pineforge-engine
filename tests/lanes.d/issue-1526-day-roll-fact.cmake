if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1526_day_roll_fact)
    pineforge_add_unit_test(test_issue_1526_day_roll_fact)
endif()
