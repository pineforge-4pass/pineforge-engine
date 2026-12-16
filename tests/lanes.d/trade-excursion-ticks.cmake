if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_trade_excursion_ticks)
    pineforge_add_unit_test(test_trade_excursion_ticks)
endif()
