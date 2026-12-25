if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_joined_chart_beside_finer_rows)
    pineforge_add_unit_test(test_joined_chart_beside_finer_rows)
endif()
