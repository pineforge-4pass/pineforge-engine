if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_accepted_table_bytes)
    pineforge_add_unit_test(test_accepted_table_bytes)
endif()
