if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_other_symbol_where_a_monday_opens_on_sunday)
    pineforge_add_unit_test(test_other_symbol_where_a_monday_opens_on_sunday)
endif()
