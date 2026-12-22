if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_forced_close_opened_lot_name)
    pineforge_add_unit_test(test_forced_close_opened_lot_name)
endif()
