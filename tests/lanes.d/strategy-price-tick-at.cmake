if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_strategy_price_tick_at)
    pineforge_add_unit_test(test_strategy_price_tick_at)
endif()
