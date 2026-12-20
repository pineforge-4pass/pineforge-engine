if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_shrinking_order_funds)
    pineforge_add_unit_test(test_shrinking_order_funds)
endif()
