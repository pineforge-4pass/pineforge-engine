if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_intraday_cap_session_legs)
    pineforge_add_unit_test(test_intraday_cap_session_legs)
endif()
