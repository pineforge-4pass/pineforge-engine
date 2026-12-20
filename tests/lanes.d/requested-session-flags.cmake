if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_requested_session_flags)
    pineforge_add_unit_test(test_requested_session_flags)
endif()
