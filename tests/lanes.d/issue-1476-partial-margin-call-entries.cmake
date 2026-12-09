if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1476_partial_margin_call_entries)
    pineforge_add_unit_test(test_issue_1476_partial_margin_call_entries)
endif()
