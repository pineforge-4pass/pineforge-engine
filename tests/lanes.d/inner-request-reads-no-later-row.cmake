if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_inner_request_reads_no_later_row)
    pineforge_add_unit_test(test_inner_request_reads_no_later_row)
endif()
