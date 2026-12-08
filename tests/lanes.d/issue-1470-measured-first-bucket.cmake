if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1470_measured_first_bucket)
    pineforge_add_unit_test(test_issue_1470_measured_first_bucket)
endif()
