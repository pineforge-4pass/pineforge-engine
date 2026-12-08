if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1263_late_fifo_guard)
    pineforge_add_unit_test(test_issue_1263_late_fifo_guard)
endif()
