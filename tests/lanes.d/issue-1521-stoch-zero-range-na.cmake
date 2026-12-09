if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1521_stoch_zero_range_na)
    pineforge_add_unit_test(test_issue_1521_stoch_zero_range_na)
endif()
