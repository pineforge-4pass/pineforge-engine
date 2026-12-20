if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_closing_print_money_test)
    pineforge_add_unit_test(test_closing_print_money_test)
endif()
