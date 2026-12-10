if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1523_close_only_stop_reversal_leg_lot)
    pineforge_add_unit_test(test_issue_1523_close_only_stop_reversal_leg_lot)
endif()
