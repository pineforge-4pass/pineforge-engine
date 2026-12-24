if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_inner_request_ahead_of_its_date)
    pineforge_add_unit_test(test_inner_request_ahead_of_its_date)
endif()
