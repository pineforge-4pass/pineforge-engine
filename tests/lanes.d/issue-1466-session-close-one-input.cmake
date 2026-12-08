if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1466_session_close_one_input)
    pineforge_add_unit_test(test_issue_1466_session_close_one_input)
endif()
