if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1529_flat_buy_stop_order_funds)
    pineforge_add_unit_test(test_issue_1529_flat_buy_stop_order_funds)
endif()
