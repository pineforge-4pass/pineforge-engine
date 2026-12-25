if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_rows_at_a_close_that_opens_again)
    pineforge_add_unit_test(test_rows_at_a_close_that_opens_again)
endif()
