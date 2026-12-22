if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_request_day_of_two_bars)
    pineforge_add_unit_test(test_request_day_of_two_bars)
endif()
