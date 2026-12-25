if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX)
    list(APPEND TEST_SOURCES test_rows_ahead_under_a_memory_limit)
    pineforge_add_unit_test(test_rows_ahead_under_a_memory_limit)
endif()
