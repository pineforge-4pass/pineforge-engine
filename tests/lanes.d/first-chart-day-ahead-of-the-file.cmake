if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_first_chart_day_ahead_of_the_file)
    pineforge_add_unit_test(test_first_chart_day_ahead_of_the_file)
endif()
