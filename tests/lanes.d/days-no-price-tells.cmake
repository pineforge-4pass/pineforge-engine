if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_days_no_price_tells)
    pineforge_add_unit_test(test_days_no_price_tells)
endif()
