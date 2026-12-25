if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_requests_calculated_again)
    pineforge_add_unit_test(test_requests_calculated_again)
endif()
