if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_finer_request_without_request_feed)
    pineforge_add_unit_test(test_finer_request_without_request_feed)
endif()
