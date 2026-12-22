if(PINEFORGE_BUILD_SOURCE_LAYER)
    list(APPEND TEST_SOURCES test_risk_limit_round_size)
    pineforge_add_unit_test(test_risk_limit_round_size)
endif()
