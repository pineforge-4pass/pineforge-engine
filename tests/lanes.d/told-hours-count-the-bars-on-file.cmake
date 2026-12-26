if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_told_hours_count_the_bars_on_file)
    pineforge_add_unit_test(test_told_hours_count_the_bars_on_file)
endif()
