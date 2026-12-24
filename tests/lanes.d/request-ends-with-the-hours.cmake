if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_request_ends_with_the_hours)
    pineforge_add_unit_test(test_request_ends_with_the_hours NO_DEFAULT_ROW ROWS
        test_request_ends_with_the_hours_plain plain
        test_request_ends_with_the_hours_close close
        test_request_ends_with_the_hours_early early
        test_request_ends_with_the_hours_both both
        test_request_ends_with_the_hours_late late)
endif()
