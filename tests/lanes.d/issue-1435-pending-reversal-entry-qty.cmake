if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1435_pending_reversal_entry_qty)
    pineforge_add_unit_test(test_issue_1435_pending_reversal_entry_qty)
endif()
