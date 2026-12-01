if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1143_coof_partial_close_reversal)
    pineforge_add_unit_test(test_issue_1143_coof_partial_close_reversal)
endif()
