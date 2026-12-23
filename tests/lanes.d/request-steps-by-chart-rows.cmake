if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_request_steps_by_chart_rows)
    pineforge_add_unit_test(test_request_steps_by_chart_rows)
endif()
