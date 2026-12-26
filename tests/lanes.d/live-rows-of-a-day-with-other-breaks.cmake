if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_rows_of_a_day_with_other_breaks)
    pineforge_add_unit_test(test_live_rows_of_a_day_with_other_breaks)
endif()
