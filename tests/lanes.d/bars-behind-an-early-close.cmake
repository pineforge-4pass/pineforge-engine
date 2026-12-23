if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_bars_behind_an_early_close)
    pineforge_add_unit_test(test_bars_behind_an_early_close)
endif()
