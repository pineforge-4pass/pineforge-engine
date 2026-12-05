if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1180_coplaced_stop_cap)
    pineforge_add_unit_test(test_issue_1180_coplaced_stop_cap)
endif()
