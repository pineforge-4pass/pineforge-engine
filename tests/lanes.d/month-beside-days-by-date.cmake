if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_month_beside_days_by_date)
    pineforge_add_unit_test(test_month_beside_days_by_date)
endif()
