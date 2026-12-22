if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_limit_order_size_at_call)
    pineforge_add_unit_test(test_limit_order_size_at_call)
endif()
