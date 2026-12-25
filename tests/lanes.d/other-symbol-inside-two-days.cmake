if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_other_symbol_inside_two_days)
    pineforge_add_unit_test(test_other_symbol_inside_two_days)
endif()
