if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1564_reversal_lot_carry)
    pineforge_add_unit_test(test_issue_1564_reversal_lot_carry)
endif()
