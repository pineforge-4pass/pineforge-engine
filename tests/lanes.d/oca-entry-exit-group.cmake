if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_oca_entry_exit_group)
    pineforge_add_unit_test(test_oca_entry_exit_group)
endif()
