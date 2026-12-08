if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_start_gate)
    pineforge_add_unit_test(test_issue_start_gate)
endif()
