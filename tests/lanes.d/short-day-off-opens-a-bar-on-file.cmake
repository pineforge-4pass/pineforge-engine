if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_short_day_off_opens_a_bar_on_file)
    pineforge_add_unit_test(test_short_day_off_opens_a_bar_on_file)
endif()
