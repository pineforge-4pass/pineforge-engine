if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_requested_days_of_dated_rows)
    pineforge_add_unit_test(test_requested_days_of_dated_rows)
endif()
