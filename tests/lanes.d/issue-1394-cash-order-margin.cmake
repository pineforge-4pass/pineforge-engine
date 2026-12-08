if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1394_cash_order_margin)
    pineforge_add_unit_test(test_issue_1394_cash_order_margin)
endif()
