if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_last_bars_of_long_requests)
    pineforge_add_unit_test(test_last_bars_of_long_requests)
endif()
