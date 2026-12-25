if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_print_in_arrays_beside_a_feed)
    pineforge_add_unit_test(test_print_in_arrays_beside_a_feed)
endif()
