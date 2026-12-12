if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_exit_born_at_entry_fill)
    pineforge_add_unit_test(test_exit_born_at_entry_fill)
endif()
