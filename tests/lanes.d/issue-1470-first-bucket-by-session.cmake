if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1470_first_bucket_by_session)
    pineforge_add_unit_test(test_issue_1470_first_bucket_by_session)
endif()
