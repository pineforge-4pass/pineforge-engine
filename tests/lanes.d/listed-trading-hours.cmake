if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_listed_trading_hours)
    pineforge_add_unit_test(test_listed_trading_hours)
endif()
