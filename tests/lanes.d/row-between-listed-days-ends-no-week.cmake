if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_row_between_listed_days_ends_no_week)
    pineforge_add_unit_test(test_row_between_listed_days_ends_no_week)
endif()
