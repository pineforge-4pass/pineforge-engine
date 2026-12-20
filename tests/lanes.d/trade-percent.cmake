if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_trade_percent_rates)
    pineforge_add_unit_test(test_trade_percent_rates)
endif()
