if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_request_ends_on_a_short_day)
    pineforge_add_unit_test(test_request_ends_on_a_short_day)
endif()
