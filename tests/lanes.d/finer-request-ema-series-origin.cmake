if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_finer_request_ema_series_origin)
    pineforge_add_unit_test(test_finer_request_ema_series_origin)
endif()
