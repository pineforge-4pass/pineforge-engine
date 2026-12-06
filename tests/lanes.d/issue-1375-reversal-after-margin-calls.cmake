if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1375_reversal_after_margin_calls)
    pineforge_add_unit_test(test_issue_1375_reversal_after_margin_calls)
endif()
