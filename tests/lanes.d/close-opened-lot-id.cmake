if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_close_opened_lot_id)
    pineforge_add_unit_test(test_close_opened_lot_id)
endif()
