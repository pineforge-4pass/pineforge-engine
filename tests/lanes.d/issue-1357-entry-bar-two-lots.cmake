if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1357_entry_bar_two_lots)
    pineforge_add_unit_test(test_issue_1357_entry_bar_two_lots)
endif()
