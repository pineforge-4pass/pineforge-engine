if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1413_gap_open_stop_reentry)
    pineforge_add_unit_test(test_issue_1413_gap_open_stop_reentry)
endif()
