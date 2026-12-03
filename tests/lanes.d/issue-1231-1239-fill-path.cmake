if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1231_1239_open_fill_sequence)
    pineforge_add_unit_test(test_issue_1231_1239_open_fill_sequence)
endif()
