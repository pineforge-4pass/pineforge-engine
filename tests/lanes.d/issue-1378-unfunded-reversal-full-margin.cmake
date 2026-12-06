if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1378_unfunded_reversal_full_margin)
    pineforge_add_unit_test(test_issue_1378_unfunded_reversal_full_margin)
endif()
