if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_chart_monday_opens_on_sunday)
    pineforge_add_unit_test(test_chart_monday_opens_on_sunday)
endif()
