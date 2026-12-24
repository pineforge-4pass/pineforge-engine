if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_close_of_requested_days)
    pineforge_add_unit_test(test_close_of_requested_days)
endif()
