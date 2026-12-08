if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1474_coof_close_same_price_extreme)
    pineforge_add_unit_test(test_issue_1474_coof_close_same_price_extreme)
endif()
