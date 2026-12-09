if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1525_withdraw_before_close_only)
    pineforge_add_unit_test(test_issue_1525_withdraw_before_close_only)
endif()
