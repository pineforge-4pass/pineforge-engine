if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_order_pool_renewal)
    pineforge_add_unit_test(test_order_pool_renewal NO_DEFAULT_ROW ROWS
        test_order_pool_renewal_calls calls
        test_order_pool_renewal_saved saved
        test_order_pool_renewal_same same
        test_order_pool_renewal_turns turns)
endif()
