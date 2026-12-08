if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1359_order_fill_recalc_with_requests)
    pineforge_add_unit_test(test_issue_1359_order_fill_recalc_with_requests)
endif()
