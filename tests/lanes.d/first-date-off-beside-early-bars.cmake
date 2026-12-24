if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_first_date_off_beside_early_bars)
    pineforge_add_unit_test(test_first_date_off_beside_early_bars)
endif()
