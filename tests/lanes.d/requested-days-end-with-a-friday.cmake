if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_requested_days_end_with_a_friday)
    pineforge_add_unit_test(test_requested_days_end_with_a_friday)
endif()
