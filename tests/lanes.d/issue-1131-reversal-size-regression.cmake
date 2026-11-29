if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1131_reversal_size_regression)
    pineforge_add_unit_test(test_issue_1131_reversal_size_regression)
endif()
