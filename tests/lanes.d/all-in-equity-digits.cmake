if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_all_in_equity_digits)
    pineforge_add_unit_test(test_all_in_equity_digits)
endif()
