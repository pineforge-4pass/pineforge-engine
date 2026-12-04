if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_coof_market_cascade_depth)
    pineforge_add_unit_test(test_coof_market_cascade_depth)
endif()
