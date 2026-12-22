if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_risk_limits_round)
    pineforge_add_unit_test(test_risk_limits_round)
endif()
