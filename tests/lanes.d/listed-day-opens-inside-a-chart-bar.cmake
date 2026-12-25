if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_listed_day_opens_inside_a_chart_bar)
    pineforge_add_unit_test(test_listed_day_opens_inside_a_chart_bar)
endif()
