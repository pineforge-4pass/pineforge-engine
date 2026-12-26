if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_entries_below_smallest_quantity)
    pineforge_add_unit_test(test_entries_below_smallest_quantity)
endif()
