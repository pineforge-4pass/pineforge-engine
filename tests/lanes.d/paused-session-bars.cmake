if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_paused_session_bars)
    pineforge_add_unit_test(test_paused_session_bars)
endif()
