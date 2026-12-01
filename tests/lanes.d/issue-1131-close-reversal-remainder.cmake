if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1131_close_reversal_remainder)
    pineforge_add_unit_test(test_issue_1131_close_reversal_remainder)
endif()
