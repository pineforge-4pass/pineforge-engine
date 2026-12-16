if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_cfd_holiday_week_month_confirm)
    pineforge_add_unit_test(test_cfd_holiday_week_month_confirm)
endif()
