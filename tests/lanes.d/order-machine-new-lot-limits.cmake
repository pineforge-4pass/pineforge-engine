if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_order_machine_new_lot_limits)
    pineforge_add_unit_test(test_order_machine_new_lot_limits)
endif()
