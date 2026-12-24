if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_inner_request_ends_with_the_chart_bar)
    pineforge_add_unit_test(test_inner_request_ends_with_the_chart_bar)
endif()
