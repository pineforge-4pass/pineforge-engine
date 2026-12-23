if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_request_inside_request)
    pineforge_add_unit_test(test_request_inside_request)
endif()
