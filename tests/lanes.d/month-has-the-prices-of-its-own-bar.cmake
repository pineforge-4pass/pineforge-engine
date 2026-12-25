if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_month_has_the_prices_of_its_own_bar)
    pineforge_add_unit_test(test_month_has_the_prices_of_its_own_bar)
endif()
