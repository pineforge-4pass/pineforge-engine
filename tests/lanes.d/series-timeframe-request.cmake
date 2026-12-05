if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_series_timeframe_request)
    pineforge_add_unit_test(test_series_timeframe_request)
endif()
