if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_own_closes_beside_rows_as_long)
    pineforge_add_unit_test(test_own_closes_beside_rows_as_long)
endif()
