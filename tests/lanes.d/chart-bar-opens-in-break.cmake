if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_chart_bar_opens_in_break)
    pineforge_add_unit_test(test_chart_bar_opens_in_break)
endif()
