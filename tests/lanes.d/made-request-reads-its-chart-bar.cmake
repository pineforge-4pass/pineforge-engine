if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_made_request_reads_its_chart_bar)
    pineforge_add_unit_test(test_made_request_reads_its_chart_bar)
endif()
