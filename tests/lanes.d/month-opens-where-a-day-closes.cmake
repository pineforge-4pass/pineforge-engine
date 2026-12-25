if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_month_opens_where_a_day_closes)
    pineforge_add_unit_test(test_month_opens_where_a_day_closes)
endif()
