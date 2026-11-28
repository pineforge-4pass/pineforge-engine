if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_request_feed_late_start_intraday)
    pineforge_add_unit_test(test_request_feed_late_start_intraday)
endif()
