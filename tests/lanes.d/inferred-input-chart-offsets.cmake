if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_inferred_input_chart_offsets)
    pineforge_add_unit_test(test_inferred_input_chart_offsets)
endif()
