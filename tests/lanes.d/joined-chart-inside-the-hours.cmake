if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_joined_chart_inside_the_hours)
    pineforge_add_unit_test(test_joined_chart_inside_the_hours)
endif()
