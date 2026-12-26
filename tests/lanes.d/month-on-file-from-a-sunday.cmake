if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_month_on_file_from_a_sunday)
    pineforge_add_unit_test(test_month_on_file_from_a_sunday)
endif()
