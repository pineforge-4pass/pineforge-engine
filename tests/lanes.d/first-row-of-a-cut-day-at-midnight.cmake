if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_first_row_of_a_cut_day_at_midnight)
    pineforge_add_unit_test(test_first_row_of_a_cut_day_at_midnight)
endif()
