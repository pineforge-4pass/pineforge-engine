if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_session_flags_shown_by_requests)
    pineforge_add_unit_test(test_session_flags_shown_by_requests)
endif()
