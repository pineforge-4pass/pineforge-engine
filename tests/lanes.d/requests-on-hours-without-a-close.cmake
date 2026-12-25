if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_requests_on_hours_without_a_close)
    pineforge_add_unit_test(test_requests_on_hours_without_a_close)
endif()
