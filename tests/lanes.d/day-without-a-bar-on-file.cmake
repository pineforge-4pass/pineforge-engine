if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_day_without_a_bar_on_file)
    pineforge_add_unit_test(test_day_without_a_bar_on_file)
endif()
