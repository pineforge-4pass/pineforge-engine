if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1127_magnified_post_reversal_cap)
    pineforge_add_unit_test(test_issue_1127_magnified_post_reversal_cap)
endif()
