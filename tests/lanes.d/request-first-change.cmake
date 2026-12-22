if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_request_first_change)
    pineforge_add_unit_test(test_request_first_change)
endif()
