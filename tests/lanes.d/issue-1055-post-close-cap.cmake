if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1055_close_then_same_side_entry_cap)
    pineforge_add_unit_test(test_issue_1055_close_then_same_side_entry_cap)
endif()
