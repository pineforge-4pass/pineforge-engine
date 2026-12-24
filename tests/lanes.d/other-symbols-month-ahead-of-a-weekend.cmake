if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_other_symbols_month_ahead_of_a_weekend)
    pineforge_add_unit_test(test_other_symbols_month_ahead_of_a_weekend)
endif()
