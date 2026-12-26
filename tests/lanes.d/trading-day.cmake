if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_trading_day)
    pineforge_add_unit_test(test_trading_day)
endif()
