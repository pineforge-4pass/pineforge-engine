if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_joined_chart_ends_with_an_early_close_on_file)
    pineforge_add_unit_test(test_joined_chart_ends_with_an_early_close_on_file)
endif()
