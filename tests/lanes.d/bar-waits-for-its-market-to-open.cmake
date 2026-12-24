if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_bar_waits_for_its_market_to_open)
    pineforge_add_unit_test(test_bar_waits_for_its_market_to_open)
endif()
