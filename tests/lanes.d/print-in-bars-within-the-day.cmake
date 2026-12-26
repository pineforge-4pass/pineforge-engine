if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_print_in_bars_within_the_day)
    pineforge_add_unit_test(test_print_in_bars_within_the_day)
endif()
