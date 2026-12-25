list(APPEND TEST_SOURCES test_matrix_end)
pineforge_add_unit_test(test_matrix_end NO_DEFAULT_ROW ROWS
    test_matrix_end_recorded recorded test_matrix_end_derived derived
    test_matrix_end_square square test_matrix_end_none none)
if(PINEFORGE_BUILD_SOURCE_LAYER AND UNIX)
    list(APPEND TEST_SOURCES test_matrix_end_run)
    pineforge_add_unit_test(test_matrix_end_run)
    list(APPEND TEST_SOURCES test_list_limits_run)
    pineforge_add_unit_test(test_list_limits_run NO_DEFAULT_ROW ROWS
        test_list_limits_script script test_list_limits_native native test_list_limits_hash hash
        test_list_limits_request request test_list_limits_constructor constructor
        test_list_limits_inside inside test_list_limits_stopped stopped)
endif()
