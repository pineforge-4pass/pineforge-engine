if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_intraday_session_quota_machine_l4a)
    pineforge_add_unit_test(test_intraday_session_quota_machine_l4a)
endif()
