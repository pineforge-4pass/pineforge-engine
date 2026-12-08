if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_fill_cap_close_at_entry_price)
    pineforge_add_unit_test(test_fill_cap_close_at_entry_price)
endif()
