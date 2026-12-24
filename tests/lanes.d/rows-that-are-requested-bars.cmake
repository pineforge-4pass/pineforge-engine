if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_rows_that_are_requested_bars)
    pineforge_add_unit_test(test_rows_that_are_requested_bars)
endif()
