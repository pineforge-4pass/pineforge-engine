if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_same_bar_order_shapes)
    pineforge_add_unit_test(test_same_bar_order_shapes)
endif()
