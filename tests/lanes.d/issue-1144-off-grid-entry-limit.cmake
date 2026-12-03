if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX)
    list(APPEND TEST_SOURCES test_issue_1144_off_grid_entry_limit)
    pineforge_add_unit_test(test_issue_1144_off_grid_entry_limit)
endif()
