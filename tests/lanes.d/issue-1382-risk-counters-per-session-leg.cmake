if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_issue_1382_risk_counters_per_session_leg)
    pineforge_add_unit_test(test_issue_1382_risk_counters_per_session_leg)
endif()
