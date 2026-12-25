if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_chart_bar_ahead_of_a_missing_one)
    pineforge_add_unit_test(test_chart_bar_ahead_of_a_missing_one)
endif()
