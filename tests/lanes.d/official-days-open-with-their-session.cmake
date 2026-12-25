if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_official_days_open_with_their_session)
    pineforge_add_unit_test(test_official_days_open_with_their_session)
endif()
