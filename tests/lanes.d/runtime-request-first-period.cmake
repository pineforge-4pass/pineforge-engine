if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_runtime_request_first_period)
    pineforge_add_unit_test(test_runtime_request_first_period)
endif()
