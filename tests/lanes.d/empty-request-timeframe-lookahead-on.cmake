if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_empty_request_timeframe_lookahead_on)
    pineforge_add_unit_test(test_empty_request_timeframe_lookahead_on)
endif()
