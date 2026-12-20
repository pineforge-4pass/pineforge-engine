if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_funds_edge_buy_stop)
    pineforge_add_unit_test(test_funds_edge_buy_stop)
endif()
