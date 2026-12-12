if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1483_gapped_from_entry_exit)
    pineforge_add_unit_test(test_issue_1483_gapped_from_entry_exit)
endif()
