if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_rows_behind_close)
    pineforge_add_unit_test(test_rows_behind_close)
endif()
