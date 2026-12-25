if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_requested_week_ends_by_the_date_on_file)
    pineforge_add_unit_test(test_requested_week_ends_by_the_date_on_file)
endif()
