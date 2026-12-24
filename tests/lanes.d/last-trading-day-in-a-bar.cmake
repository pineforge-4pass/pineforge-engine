if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_last_trading_day_in_a_bar)
    pineforge_add_unit_test(test_last_trading_day_in_a_bar)
endif()
