if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_running_month_beside_days_at_midnight)
    pineforge_add_unit_test(test_running_month_beside_days_at_midnight)
endif()
