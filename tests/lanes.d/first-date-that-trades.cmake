if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_first_date_that_trades)
    pineforge_add_unit_test(test_first_date_that_trades)
endif()
