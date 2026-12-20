if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_reducing_order_price_test)
    pineforge_add_unit_test(test_reducing_order_price_test)
endif()
