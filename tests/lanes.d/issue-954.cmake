if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_currency_receipt_failure)
    pineforge_add_unit_test(test_currency_receipt_failure)
endif()
