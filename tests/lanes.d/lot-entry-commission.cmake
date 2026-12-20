if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_lot_entry_commission)
    pineforge_add_unit_test(test_lot_entry_commission)
endif()
