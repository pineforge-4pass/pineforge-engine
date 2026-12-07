if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_range_end_order_not_filled)
    pineforge_add_unit_test(test_range_end_order_not_filled)
endif()
