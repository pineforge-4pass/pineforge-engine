if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_longer_requests_beside_days)
    pineforge_add_unit_test(test_longer_requests_beside_days)
endif()
