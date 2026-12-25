if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_array_days_open_with_their_trading)
    pineforge_add_unit_test(test_array_days_open_with_their_trading)
endif()
