if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_counted_days_on_a_chart_of_weeks)
    pineforge_add_unit_test(test_counted_days_on_a_chart_of_weeks)
endif()
