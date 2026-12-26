if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_several_days_have_prices_of_days_on_file)
    pineforge_add_unit_test(test_several_days_have_prices_of_days_on_file)
endif()
