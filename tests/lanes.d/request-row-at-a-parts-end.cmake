if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_request_row_at_a_parts_end)
    pineforge_add_unit_test(test_request_row_at_a_parts_end)
endif()
