if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_bar_on_file_ends_with_its_date)
    pineforge_add_unit_test(test_bar_on_file_ends_with_its_date)
endif()
