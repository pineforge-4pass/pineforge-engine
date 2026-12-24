if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_file_that_begins_inside_a_month)
    pineforge_add_unit_test(test_file_that_begins_inside_a_month)
endif()
