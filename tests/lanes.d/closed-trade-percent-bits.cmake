if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_closed_trade_percent_bits)
    pineforge_add_unit_test(test_closed_trade_percent_bits)
endif()
