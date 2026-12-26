if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_rows_that_show_a_day)
    pineforge_add_unit_test(test_rows_that_show_a_day)
endif()
