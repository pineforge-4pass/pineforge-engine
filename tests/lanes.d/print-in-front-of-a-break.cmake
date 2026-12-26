if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_print_in_front_of_a_break)
    pineforge_add_unit_test(test_print_in_front_of_a_break)
endif()
