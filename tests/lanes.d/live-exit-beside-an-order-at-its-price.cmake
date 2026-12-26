if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_exit_beside_an_order_at_its_price)
    pineforge_add_unit_test(test_live_exit_beside_an_order_at_its_price)
endif()
