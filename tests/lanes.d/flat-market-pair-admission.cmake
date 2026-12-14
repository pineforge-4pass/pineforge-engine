if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_flat_market_pair_admission)
    pineforge_add_unit_test(test_flat_market_pair_admission)
endif()
