if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_made_requests_of_exchange_days)
    pineforge_add_unit_test(test_made_requests_of_exchange_days)
endif()
