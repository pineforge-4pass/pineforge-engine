if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_trade_start_resting_entry)
    pineforge_add_unit_test(test_trade_start_resting_entry)
endif()
