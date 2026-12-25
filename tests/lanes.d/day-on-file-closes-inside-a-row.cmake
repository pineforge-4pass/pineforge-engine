if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_day_on_file_closes_inside_a_row)
    pineforge_add_unit_test(test_day_on_file_closes_inside_a_row)
endif()
