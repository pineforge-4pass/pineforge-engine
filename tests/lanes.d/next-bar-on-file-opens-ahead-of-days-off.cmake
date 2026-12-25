if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_next_bar_on_file_opens_ahead_of_days_off)
    pineforge_add_unit_test(test_next_bar_on_file_opens_ahead_of_days_off)
endif()
