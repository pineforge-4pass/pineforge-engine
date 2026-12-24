if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_pine_ticker_id)
    pineforge_add_unit_test(test_pine_ticker_id)
endif()
