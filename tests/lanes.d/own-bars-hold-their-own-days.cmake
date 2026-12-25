if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_own_bars_hold_their_own_days)
    pineforge_add_unit_test(test_own_bars_hold_their_own_days)
endif()
