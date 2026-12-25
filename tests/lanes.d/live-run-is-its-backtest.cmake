if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_run_is_its_backtest)
    pineforge_add_unit_test(test_live_run_is_its_backtest)
endif()
