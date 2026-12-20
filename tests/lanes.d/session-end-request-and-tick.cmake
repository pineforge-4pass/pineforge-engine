if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_session_end_request_and_tick)
    pineforge_add_unit_test(test_session_end_request_and_tick)
endif()
