if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_bars_on_a_date_without_a_day)
    pineforge_add_unit_test(test_bars_on_a_date_without_a_day)
endif()
