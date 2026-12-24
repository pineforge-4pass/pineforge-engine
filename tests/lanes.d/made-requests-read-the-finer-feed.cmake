if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_made_requests_read_the_finer_feed)
    pineforge_add_unit_test(test_made_requests_read_the_finer_feed)
endif()
