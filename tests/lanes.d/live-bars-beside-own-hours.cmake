if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_bars_beside_own_hours)
    pineforge_add_unit_test(test_live_bars_beside_own_hours)
endif()
