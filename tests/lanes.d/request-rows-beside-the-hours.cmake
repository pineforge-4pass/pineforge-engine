if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_request_rows_beside_the_hours)
    pineforge_add_unit_test(test_request_rows_beside_the_hours)
endif()
