if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_official_bars_beside_midnight_weeks)
    pineforge_add_unit_test(test_official_bars_beside_midnight_weeks)
endif()
