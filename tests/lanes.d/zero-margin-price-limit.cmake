if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_zero_margin_price_limit)
    pineforge_add_unit_test(test_zero_margin_price_limit)
endif()
