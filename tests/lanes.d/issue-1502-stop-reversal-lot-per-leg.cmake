if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1502_stop_reversal_lot_per_leg)
    pineforge_add_unit_test(test_issue_1502_stop_reversal_lot_per_leg)
endif()
