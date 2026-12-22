if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_week_month_of_written_hours)
    pineforge_add_unit_test(test_week_month_of_written_hours)
endif()
