if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_script_market_order_in_group)
    pineforge_add_unit_test(test_script_market_order_in_group)
endif()
