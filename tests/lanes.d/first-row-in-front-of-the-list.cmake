if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_first_row_in_front_of_the_list)
    pineforge_add_unit_test(test_first_row_in_front_of_the_list)
endif()
