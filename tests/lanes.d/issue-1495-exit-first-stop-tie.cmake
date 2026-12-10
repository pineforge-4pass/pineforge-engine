if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1495_exit_first_stop_tie)
    pineforge_add_unit_test(test_issue_1495_exit_first_stop_tie)
endif()
