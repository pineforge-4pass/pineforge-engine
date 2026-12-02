if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1226_finer_request_range_start)
    pineforge_add_unit_test(test_issue_1226_finer_request_range_start)
endif()
