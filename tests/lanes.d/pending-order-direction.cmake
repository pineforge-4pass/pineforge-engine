if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_pending_order_direction)
    pineforge_add_unit_test(test_pending_order_direction)
endif()
