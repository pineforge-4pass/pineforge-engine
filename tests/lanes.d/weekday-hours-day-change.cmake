if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX)
    list(APPEND TEST_SOURCES test_weekday_hours_day_change)
    pineforge_add_unit_test(test_weekday_hours_day_change NO_DEFAULT_ROW ROWS
        test_weekday_hours_friday friday test_weekday_hours_month month
        test_weekday_hours_change change test_weekday_hours_evening evening
        test_weekday_hours_two_days two_days test_time_steps_before_data time_before
        test_time_steps_after_data time_after test_time_steps_closed_end time_closed
        test_time_steps_over_a_hole time_hole test_time_with_a_weekday_that_cannot_be_read wrong_weekday)
endif()
