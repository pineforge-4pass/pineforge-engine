if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_requests_on_rows_at_midnight)
    pineforge_add_unit_test(test_requests_on_rows_at_midnight)
endif()
