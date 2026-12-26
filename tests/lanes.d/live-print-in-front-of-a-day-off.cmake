if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_print_in_front_of_a_day_off)
    pineforge_add_unit_test(test_live_print_in_front_of_a_day_off)
endif()
