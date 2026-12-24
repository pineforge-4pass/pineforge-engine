if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_lookahead_each_trade)
    pineforge_add_unit_test(test_live_lookahead_each_trade)
endif()
