if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_entry_limit_tick_rounding)
    pineforge_add_unit_test(test_entry_limit_tick_rounding)
endif()
