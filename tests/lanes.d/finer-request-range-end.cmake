if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_finer_request_range_end)
    pineforge_add_unit_test(test_finer_request_range_end)
endif()
