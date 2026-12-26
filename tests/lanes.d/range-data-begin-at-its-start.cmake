if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_range_data_begin_at_its_start)
    pineforge_add_unit_test(test_range_data_begin_at_its_start)
endif()
