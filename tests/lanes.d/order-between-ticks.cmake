if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_order_between_ticks)
    pineforge_add_unit_test(test_order_between_ticks)
endif()
