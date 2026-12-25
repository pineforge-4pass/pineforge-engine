if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_joined_bar_ends_with_the_last_day_on_file)
    pineforge_add_unit_test(test_joined_bar_ends_with_the_last_day_on_file)
endif()
