if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_all_in_order_at_its_level)
    pineforge_add_unit_test(test_all_in_order_at_its_level)
endif()
