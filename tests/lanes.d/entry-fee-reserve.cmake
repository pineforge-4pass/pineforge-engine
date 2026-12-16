if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_entry_fee_reserve)
    pineforge_add_unit_test(test_entry_fee_reserve)
endif()
