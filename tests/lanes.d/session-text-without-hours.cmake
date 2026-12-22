if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_session_text_without_hours)
    pineforge_add_unit_test(test_session_text_without_hours)
endif()
