if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_chart_tsi_first_values)
    pineforge_add_unit_test(test_chart_tsi_first_values)
endif()

list(APPEND TEST_SOURCES test_stochrsi_cross_plateau)
pineforge_add_unit_test(test_stochrsi_cross_plateau)
