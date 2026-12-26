if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_account_currency_rate_missing)
    pineforge_add_unit_test(test_account_currency_rate_missing)
endif()
