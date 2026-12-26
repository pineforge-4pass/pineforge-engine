if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_months_without_dividends_at_a_close)
    pineforge_add_unit_test(test_months_without_dividends_at_a_close)
endif()
