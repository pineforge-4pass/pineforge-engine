if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1477_two_completion_request_history)
    pineforge_add_unit_test(test_issue_1477_two_completion_request_history)
endif()
