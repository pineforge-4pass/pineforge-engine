if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_requests_end_with_a_saturday_chart_bar)
    pineforge_add_unit_test(test_requests_end_with_a_saturday_chart_bar)
endif()
