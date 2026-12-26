if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_bars_behind_a_noon)
    pineforge_add_unit_test(test_live_bars_behind_a_noon)
endif()
