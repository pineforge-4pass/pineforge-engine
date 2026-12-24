if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_last_row_ends_its_bar)
    pineforge_add_unit_test(test_last_row_ends_its_bar)
endif()
