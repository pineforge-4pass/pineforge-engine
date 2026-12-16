if(PINEFORGE_BUILD_SOURCE_LAYER)
    foreach(test IN ITEMS test_first_requested_close test_request_chart_intervals
                          test_request_data_window test_requested_buckets_at_chart_start)
        list(APPEND TEST_SOURCES ${test})
        pineforge_add_unit_test(${test})
    endforeach()
endif()
