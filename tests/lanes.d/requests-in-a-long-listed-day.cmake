if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_requests_in_a_long_listed_day)
    pineforge_add_unit_test(test_requests_in_a_long_listed_day)
endif()
