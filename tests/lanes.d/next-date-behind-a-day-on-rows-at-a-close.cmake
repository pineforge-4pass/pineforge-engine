if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_next_date_behind_a_day_on_rows_at_a_close)
    pineforge_add_unit_test(test_next_date_behind_a_day_on_rows_at_a_close)
endif()
