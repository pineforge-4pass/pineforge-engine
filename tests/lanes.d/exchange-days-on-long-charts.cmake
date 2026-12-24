if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_exchange_days_on_long_charts)
    pineforge_add_unit_test(test_exchange_days_on_long_charts)
endif()
