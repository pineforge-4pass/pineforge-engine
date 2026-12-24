if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_other_symbol_beside_a_few_days)
    pineforge_add_unit_test(test_other_symbol_beside_a_few_days)
endif()
