if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1283_partial_first_bucket)
    pineforge_add_unit_test(test_issue_1283_partial_first_bucket)
endif()
