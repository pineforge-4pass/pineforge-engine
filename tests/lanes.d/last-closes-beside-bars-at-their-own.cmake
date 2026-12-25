if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_last_closes_beside_bars_at_their_own)
    pineforge_add_unit_test(test_last_closes_beside_bars_at_their_own)
endif()
