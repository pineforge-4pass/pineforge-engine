if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1052_same_id_entry_exit_labels)
    pineforge_add_unit_test(test_issue_1052_same_id_entry_exit_labels)
endif()
