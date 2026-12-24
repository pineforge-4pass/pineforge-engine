if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_request_before_a_pause)
    pineforge_add_unit_test(test_request_before_a_pause)
endif()
