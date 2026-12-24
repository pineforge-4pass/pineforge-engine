if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_trade_times)
    pineforge_add_unit_test(test_live_trade_times)
endif()
