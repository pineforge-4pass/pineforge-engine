if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_order_exit_odd_levels)
    pineforge_add_unit_test(test_order_exit_odd_levels)
endif()
