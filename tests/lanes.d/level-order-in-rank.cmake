if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_level_order_in_rank)
    pineforge_add_unit_test(test_level_order_in_rank)
endif()
