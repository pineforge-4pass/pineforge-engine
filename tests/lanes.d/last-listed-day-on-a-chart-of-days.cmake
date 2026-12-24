if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_last_listed_day_on_a_chart_of_days)
    pineforge_add_unit_test(test_last_listed_day_on_a_chart_of_days)
endif()
