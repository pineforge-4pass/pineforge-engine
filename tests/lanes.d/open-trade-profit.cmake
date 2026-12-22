if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_open_trade_profit)
    pineforge_add_unit_test(test_open_trade_profit)
endif()
