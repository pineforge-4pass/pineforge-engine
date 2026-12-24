if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_each_run_has_its_own_trading_days)
    pineforge_add_unit_test(test_each_run_has_its_own_trading_days)
endif()
