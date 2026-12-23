if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_hourly_day_request)
    pineforge_add_unit_test(test_hourly_day_request)
endif()
