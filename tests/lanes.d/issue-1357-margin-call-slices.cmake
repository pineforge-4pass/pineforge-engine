if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1357_margin_call_slices)
    pineforge_add_unit_test(test_issue_1357_margin_call_slices)
endif()
