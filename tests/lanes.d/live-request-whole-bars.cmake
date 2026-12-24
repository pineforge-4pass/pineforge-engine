if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_request_whole_bars)
    pineforge_add_unit_test(test_live_request_whole_bars)
endif()
