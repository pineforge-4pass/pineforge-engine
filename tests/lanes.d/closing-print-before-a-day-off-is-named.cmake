if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_closing_print_before_a_day_off_is_named)
    pineforge_add_unit_test(test_closing_print_before_a_day_off_is_named)
endif()
