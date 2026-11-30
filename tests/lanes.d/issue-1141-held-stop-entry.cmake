if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1141_held_stop_entry)
    pineforge_add_unit_test(test_issue_1141_held_stop_entry)
endif()
