if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_live_session_words)
    pineforge_add_unit_test(test_live_session_words)
endif()
