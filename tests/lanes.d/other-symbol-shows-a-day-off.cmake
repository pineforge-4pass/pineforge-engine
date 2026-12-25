if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_other_symbol_shows_a_day_off)
    pineforge_add_unit_test(test_other_symbol_shows_a_day_off)
endif()
