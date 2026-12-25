if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_buy_hold_first_trade)
    pineforge_add_unit_test(test_buy_hold_first_trade)
endif()
