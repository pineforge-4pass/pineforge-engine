if(PINEFORGE_BUILD_SOURCE_LAYER AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND TEST_SOURCES test_request_caller_open_rows test_request_caller_file_reads)
    pineforge_add_unit_test(test_request_caller_open_rows NO_DEFAULT_ROW ROWS
        test_request_caller_equal_steps regular
        test_request_caller_uneven_steps irregular
        test_request_caller_runtime_rows runtime
        test_request_caller_hourly_size hourly-size
        test_request_caller_hourly_order hourly-order
        test_request_caller_hourly_gaps hourly-gaps
        test_request_caller_hourly_last_bar hourly-last-bar
        test_request_caller_hourly_one_bar hourly-one-bar
        test_request_caller_revised_rows revised
        test_request_caller_single_numbers single-numbers)
    pineforge_add_unit_test(test_request_caller_file_reads)
    # Forty million numbers: only the profile that runs the slow rows.
    set_tests_properties(test_request_caller_equal_steps PROPERTIES LABELS "slow")
endif()
