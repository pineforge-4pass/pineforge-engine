if(UNIX)
    list(APPEND TEST_SOURCES test_row_reads_keep_nothing)
    pineforge_add_unit_test(test_row_reads_keep_nothing)
endif()
