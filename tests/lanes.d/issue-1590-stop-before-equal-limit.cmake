if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1590_stop_before_equal_limit)
    pineforge_add_unit_test(test_issue_1590_stop_before_equal_limit)
endif()
