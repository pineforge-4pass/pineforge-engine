if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_night_behind_own_bars)
    pineforge_add_unit_test(test_night_behind_own_bars)
endif()
