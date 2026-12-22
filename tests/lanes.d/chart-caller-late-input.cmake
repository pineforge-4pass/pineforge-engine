if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_chart_caller_late_input)
    pineforge_add_unit_test(test_chart_caller_late_input)
endif()
