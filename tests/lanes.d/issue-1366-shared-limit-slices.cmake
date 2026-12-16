if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1366_shared_limit_slices)
    pineforge_add_unit_test(test_issue_1366_shared_limit_slices)
endif()
