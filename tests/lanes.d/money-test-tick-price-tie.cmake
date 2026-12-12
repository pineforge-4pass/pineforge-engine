if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_money_test_tick_price_tie)
    pineforge_add_unit_test(test_money_test_tick_price_tie)
endif()
