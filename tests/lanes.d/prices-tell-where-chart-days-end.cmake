if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_prices_tell_where_chart_days_end)
    pineforge_add_unit_test(test_prices_tell_where_chart_days_end)
endif()
