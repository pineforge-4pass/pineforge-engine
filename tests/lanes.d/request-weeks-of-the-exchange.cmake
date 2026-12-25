if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_request_weeks_of_the_exchange)
    pineforge_add_unit_test(test_request_weeks_of_the_exchange)
endif()
