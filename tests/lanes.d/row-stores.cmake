if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX)
    list(APPEND TEST_SOURCES test_row_stores)
    pineforge_add_unit_test(test_row_stores)
endif()
