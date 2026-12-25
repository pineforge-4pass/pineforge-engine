if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_chart_of_listed_days)
    pineforge_add_unit_test(test_chart_of_listed_days)
endif()
