if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_ta_range_na_bars)
    pineforge_add_unit_test(test_ta_range_na_bars)
endif()
