if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_bar_on_file_opens_on_a_day_left_out)
    pineforge_add_unit_test(test_bar_on_file_opens_on_a_day_left_out)
endif()
