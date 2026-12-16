if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_entry_no_units_ends_id)
    pineforge_add_unit_test(test_entry_no_units_ends_id)
endif()
