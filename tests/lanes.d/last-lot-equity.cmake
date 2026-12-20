if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_last_lot_equity)
    pineforge_add_unit_test(test_last_lot_equity)
endif()
