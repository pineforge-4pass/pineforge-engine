if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_early_closes_in_requests_on_rows_at_a_close)
    pineforge_add_unit_test(test_early_closes_in_requests_on_rows_at_a_close)
endif()
