if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_days_on_file_without_rows)
    pineforge_add_unit_test(test_days_on_file_without_rows)
endif()
