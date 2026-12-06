if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1282_leg_start_buckets)
    pineforge_add_unit_test(test_issue_1282_leg_start_buckets)
endif()
