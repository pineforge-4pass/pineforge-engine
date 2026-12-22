list(APPEND TEST_SOURCES test_matrix_end)
pineforge_add_unit_test(test_matrix_end NO_DEFAULT_ROW ROWS
    test_matrix_end_recorded recorded test_matrix_end_derived derived
    test_matrix_end_square square)
if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX)
    list(APPEND TEST_SOURCES test_matrix_end_run)
    pineforge_add_unit_test(test_matrix_end_run)
endif()
