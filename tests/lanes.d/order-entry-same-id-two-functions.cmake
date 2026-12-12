if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_order_entry_same_id_two_functions)
    pineforge_add_unit_test(test_order_entry_same_id_two_functions)
endif()
