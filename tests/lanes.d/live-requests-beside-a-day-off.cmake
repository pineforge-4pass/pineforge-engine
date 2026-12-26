if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_requests_beside_a_day_off)
    pineforge_add_unit_test(test_live_requests_beside_a_day_off)
endif()
