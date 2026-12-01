if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_limit_tick_exceedance)
    pineforge_add_unit_test(test_limit_tick_exceedance)
endif()
