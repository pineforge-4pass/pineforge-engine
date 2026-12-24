if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_made_request_on_a_late_day)
    pineforge_add_unit_test(test_made_request_on_a_late_day)
endif()
